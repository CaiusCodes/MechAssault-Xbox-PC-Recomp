#include "signal_client.h"

#include "trust_store.h"

#include <rtc/rtc.hpp>

#include <array>
#include <cctype>
#include <cstdio>
#include <random>
#include <regex>

namespace online {

namespace {

constexpr const char *kBase64Url = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_";

// The host part of a ws:// or wss:// URL, lower case; empty if it is neither.
std::string HostOf(const std::string &url, bool &secure) {
	static const std::regex kUrl(R"(^(wss?)://(\[[0-9A-Fa-f:.]+\]|[A-Za-z0-9.-]+)(:[0-9]{1,5})?(/[^\s]*)?$)");
	std::smatch match;
	if (!std::regex_match(url, match, kUrl))
		return {};
	secure = match[1] == "wss";
	std::string host = match[2];
	for (char &c : host)
		c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
	return host;
}

} // namespace

std::string NewGuestKey() {
	std::random_device random; // the system's random source on Windows and Linux
	std::array<unsigned char, 33> bytes{};
	for (size_t i = 0; i < 32; ++i)
		bytes[i] = static_cast<unsigned char>(random() & 0xFF);
	std::string key;
	for (size_t i = 0; i < 33; i += 3) {
		const unsigned value = (bytes[i] << 16) | (bytes[i + 1] << 8) | bytes[i + 2];
		for (int shift = 18; shift >= 0; shift -= 6)
			key += kBase64Url[(value >> shift) & 63];
	}
	key.resize(43); // 256 bits
	return key;
}

std::string NewStandIn() {
	std::random_device random;
	const unsigned value = random();
	return "10." + std::to_string(value & 0xFF) + "." + std::to_string((value >> 8) & 0xFF) + "." +
	       std::to_string(1 + ((value >> 16) & 0xFFFF) % 254);
}

bool ValidGuestKey(const std::string &text) {
	static const std::regex kKey(R"(^[A-Za-z0-9_-]{43}$)");
	return std::regex_match(text, kKey);
}

bool AllowedServerUrl(const std::string &url) {
	bool secure = false;
	const std::string host = HostOf(url, secure);
	if (host.empty())
		return false;
	return secure || host == "127.0.0.1" || host == "localhost" || host == "[::1]";
}

std::string UrlEncode(const std::string &text) {
	std::string out;
	for (unsigned char c : text) {
		if (std::isalnum(c) || c == '-' || c == '_' || c == '.' || c == '~') {
			out += static_cast<char>(c);
		} else {
			char hex[4];
			std::snprintf(hex, sizeof hex, "%%%02X", c);
			out += hex;
		}
	}
	return out;
}

SignalClient::SignalClient(const std::string &url, const ClientIdentity &identity, std::function<void()> wake)
    : mWake(std::move(wake)) {
	rtc::WebSocketConfiguration config;
	config.maxMessageSize = kMaxServerMessage;
	config.pingInterval = std::chrono::seconds(20);
	config.connectionTimeout = std::chrono::seconds(10);
	config.disableTlsVerification = false;
	config.caCertificatePemFile = TrustedRoots(); // PEM text, not a path
	mSocket = std::make_shared<rtc::WebSocket>(config);
	if (!AllowedServerUrl(url)) {
		mClosed = true; // never sent in the clear, nor anywhere but a server
		return;
	}
	mSocket->onOpen([this] {
		{
			std::lock_guard lock(mMutex);
			mOpen = true;
			mChanged.notify_all();
		}
		if (mWake)
			mWake();
	});
	mSocket->onClosed([this] {
		{
			std::lock_guard lock(mMutex);
			mClosed = true;
			mChanged.notify_all();
		}
		if (mWake)
			mWake();
	});
	mSocket->onError([this](std::string) {
		{
			std::lock_guard lock(mMutex);
			mClosed = true;
			mChanged.notify_all();
		}
		if (mWake)
			mWake();
	});
	mSocket->onMessage([this](rtc::message_variant data) {
		if (auto *frame = std::get_if<rtc::binary>(&data)) {
			// the room's relay; anything else the server says is text
			{
				std::lock_guard lock(mMutex);
				if (mFrames.size() >= kMaxWaitingFrames || frame->empty())
					return;
				mFrames.push_back(std::move(*frame));
			}
			if (mWake)
				mWake();
			return;
		}
		if (!std::holds_alternative<std::string>(data))
			return;
		auto message = Json::parse(std::get<std::string>(data), nullptr, false);
		if (message.is_discarded() || !message.is_object() || !message.contains("type") || !message["type"].is_string())
			return;
		{
			std::lock_guard lock(mMutex);
			mQueue.push_back(std::move(message));
			mChanged.notify_all();
		}
		if (mWake)
			mWake();
	});
	rtc::WebSocket::Headers headers;
	headers["User-Agent"] = identity.product + " (recomp-online/1)";
	if (ValidGuestKey(identity.guestKey))
		headers["X-Online-Guest"] = identity.guestKey;
	if (identity.build > 0)
		headers["X-Online-Build"] = std::to_string(identity.build);
	try {
		mSocket->open(url, headers);
	} catch (const std::exception &) {
		std::lock_guard lock(mMutex);
		mClosed = true;
	}
}

SignalClient::~SignalClient() {
	mSocket->resetCallbacks();
	mSocket->close();
}

std::optional<Json> SignalClient::Next(Millis timeout) {
	std::unique_lock lock(mMutex);
	mChanged.wait_for(lock, timeout, [this] { return !mQueue.empty() || mClosed; });
	if (mQueue.empty())
		return std::nullopt;
	Json message = std::move(mQueue.front());
	mQueue.pop_front();
	return message;
}

bool SignalClient::SendBinary(const std::byte *data, size_t size) {
	if (!Open())
		return false;
	try {
		return mSocket->send(data, size);
	} catch (const std::exception &) {
		return false;
	}
}

std::optional<std::vector<std::byte>> SignalClient::NextFrame() {
	std::lock_guard lock(mMutex);
	if (mFrames.empty())
		return std::nullopt;
	auto frame = std::move(mFrames.front());
	mFrames.pop_front();
	return frame;
}

bool SignalClient::Send(const Json &message) {
	if (!Open())
		return false;
	try {
		return mSocket->send(message.dump());
	} catch (const std::exception &) {
		return false;
	}
}

bool SignalClient::Open() const {
	std::lock_guard lock(mMutex);
	return mOpen && !mClosed;
}

bool SignalClient::Closed() const {
	std::lock_guard lock(mMutex);
	return mClosed;
}

void SignalClient::Close() { mSocket->close(); }

std::optional<Json> Snapshot(const std::string &url, Millis timeout, const ClientIdentity &identity) {
	SignalClient client(url, identity);
	return client.Next(timeout);
}

} // namespace online
