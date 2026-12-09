#include "signal_client.h"

#include <rtc/rtc.hpp>

#include <cctype>
#include <cstdio>

namespace online {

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

SignalClient::SignalClient(const std::string &url) {
	rtc::WebSocketConfiguration config;
	config.maxMessageSize = kMaxServerMessage;
	config.pingInterval = std::chrono::seconds(20);
	config.connectionTimeout = std::chrono::seconds(10);
	mSocket = std::make_shared<rtc::WebSocket>(config);
	mSocket->onOpen([this] {
		std::lock_guard lock(mMutex);
		mOpen = true;
		mChanged.notify_all();
	});
	mSocket->onClosed([this] {
		std::lock_guard lock(mMutex);
		mClosed = true;
		mChanged.notify_all();
	});
	mSocket->onError([this](std::string) {
		std::lock_guard lock(mMutex);
		mClosed = true;
		mChanged.notify_all();
	});
	mSocket->onMessage([this](rtc::message_variant data) {
		if (!std::holds_alternative<std::string>(data))
			return; // the server speaks text only
		auto message = Json::parse(std::get<std::string>(data), nullptr, false);
		if (message.is_discarded() || !message.is_object() || !message.contains("type") || !message["type"].is_string())
			return;
		std::lock_guard lock(mMutex);
		mQueue.push_back(std::move(message));
		mChanged.notify_all();
	});
	mSocket->open(url);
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

std::optional<Json> Snapshot(const std::string &url, Millis timeout) {
	SignalClient client(url);
	return client.Next(timeout);
}

} // namespace online
