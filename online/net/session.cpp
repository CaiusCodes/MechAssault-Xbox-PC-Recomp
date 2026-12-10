#include "session.h"

#include <rtc/rtc.hpp>

#include <cctype>
#include <cstdlib>

namespace online {

namespace {

constexpr size_t kMaxWaitingSignals = 64;
constexpr size_t kMaxQueuedDatagrams = 4096; // beyond this, received data waiting for Tick is dropped
constexpr auto kRenewRetry = std::chrono::seconds(60);
constexpr auto kRenewLead = std::chrono::minutes(8); // inside the server's 10-minute renew window

int MemberNumber(const std::string &id) { return id.size() > 1 ? std::atoi(id.c_str() + 1) : 0; }

// TURN over UDP from the server's ice server list ("turn:host:port[?transport=udp]"); nothing else.
std::vector<rtc::IceServer> TurnServers(const Json &list) {
	std::vector<rtc::IceServer> servers;
	if (!list.is_array())
		return servers;
	for (const auto &entry : list) {
		if (!entry.is_object() || !entry.contains("urls") || !entry["username"].is_string() ||
		    !entry["credential"].is_string())
			continue;
		std::vector<std::string> urls;
		if (entry["urls"].is_string())
			urls.push_back(entry["urls"]);
		else if (entry["urls"].is_array())
			for (const auto &u : entry["urls"])
				if (u.is_string())
					urls.push_back(u);
		for (std::string url : urls) {
			if (url.rfind("turn:", 0) != 0)
				continue;
			url = url.substr(5);
			if (auto query = url.find('?'); query != std::string::npos) {
				if (url.substr(query) != "?transport=udp")
					continue;
				url = url.substr(0, query);
			}
			auto colon = url.rfind(':');
			if (colon == std::string::npos || url.find(']') > colon && url.find('[') != std::string::npos)
				continue;
			std::string host = url.substr(0, colon);
			if (host.size() > 2 && host.front() == '[' && host.back() == ']')
				host = host.substr(1, host.size() - 2);
			int port = std::atoi(url.c_str() + colon + 1);
			if (host.empty() || port <= 0 || port > 65535)
				continue;
			servers.emplace_back(host, static_cast<uint16_t>(port), entry["username"].get<std::string>(),
			                     entry["credential"].get<std::string>(), rtc::IceServer::RelayType::TurnUdp);
		}
	}
	return servers;
}

const char *TypeName(rtc::Candidate::Type type) {
	switch (type) {
	case rtc::Candidate::Type::Host:
		return "host";
	case rtc::Candidate::Type::ServerReflexive:
		return "srflx";
	case rtc::Candidate::Type::PeerReflexive:
		return "prflx";
	case rtc::Candidate::Type::Relayed:
		return "relay";
	default:
		return "unknown";
	}
}

} // namespace

struct Session::Link {
	int gen = 0;
	bool offerer = false;
	bool answered = false;
	bool connected = false;
	bool open = false;
	size_t remoteCandidates = 0;
	std::shared_ptr<rtc::PeerConnection> pc;
	std::shared_ptr<rtc::DataChannel> channel;
	std::string localType, localAddress, remoteType, remoteAddress;
};

struct Session::Peer {
	std::string id;
	std::string name;
	std::string addr;
	// Reached through the room's relay: no WebRTC, datagrams sealed with `seal` (empty: no usable key).
	bool relayed = false;
	int number = 0;
	std::shared_ptr<SealedPair> seal;
	std::shared_ptr<Link> link;     // the newest connection
	std::shared_ptr<Link> previous; // the open one the game uses while `link` connects
	std::vector<Json> waiting;      // signals that came before this member's relay credentials
	uint64_t messagesSent = 0, messagesReceived = 0;
	int redials = 0;
};

std::shared_ptr<Session> Session::Create(SignalClient &signal, SessionConfig config, const Json &welcome) {
	std::shared_ptr<Session> session(new Session(signal, std::move(config)));
	session->Welcome(welcome);
	return session;
}

Session::Session(SignalClient &signal, SessionConfig config) : mSignal(signal), mConfig(std::move(config)) {}

Session::~Session() { Close(); }

void Session::Log(std::string line) { mLog.push_back(std::move(line)); }

void Session::Post(std::function<void()> event) {
	{
		std::lock_guard lock(mEventsMutex);
		mEvents.push_back(std::move(event));
	}
	if (mConfig.wake)
		mConfig.wake();
}

void Session::Pump() {
	std::vector<std::function<void()>> events;
	std::deque<Datagram> data;
	{
		std::lock_guard lock(mEventsMutex);
		events.swap(mEvents);
		data.swap(mData);
	}
	DataCallback callback;
	{
		std::lock_guard lock(mMutex);
		for (auto &event : events)
			event();
		for (auto &d : data)
			if (auto it = mPeers.find(d.from); it != mPeers.end())
				++it->second.messagesReceived;
		callback = mOnData;
	}
	if (callback)
		for (auto &d : data)
			callback(d.from, d.data.data(), d.data.size());
	CloseWaiting();
}

void Session::CloseLater(const std::shared_ptr<Link> &link) {
	if (link && link->pc) {
		link->pc->resetCallbacks();
		mClosing.push_back(link->pc);
	}
}

void Session::CloseWaiting() {
	std::vector<std::shared_ptr<rtc::PeerConnection>> closing;
	{
		std::lock_guard lock(mMutex);
		closing = std::exchange(mClosing, {});
	}
	for (auto &pc : closing)
		pc->close();
}

std::vector<std::string> Session::TakeLog() {
	std::lock_guard lock(mMutex);
	return std::exchange(mLog, {});
}

std::string Session::Failure() {
	std::lock_guard lock(mMutex);
	return mFailure;
}

bool Session::Ready() const {
	if (mStopped)
		return false;
	return mConfig.privacy == Privacy::Direct || !mRelayServers.empty();
}

namespace {


// The room's relay frame format (signal/src/wsrelay.ts).
constexpr uint8_t kFrameVersion = 1;
constexpr size_t kFrameMaxEntries = 16;

} // namespace

void Session::RelayPeer(Peer &peer, const Json &member) {
	peer.relayed = true;
	peer.number = MemberNumber(peer.id);
	peer.seal.reset();
	const auto pub = ParseSealPublic(member.value("key", ""));
	auto pair = mConfig.sealKey && pub ? SealedPair::Make(*mConfig.sealKey, *pub, mRoom, MemberNumber(mMe), peer.number)
	                                   : std::nullopt;
	if (pair)
		peer.seal = std::make_shared<SealedPair>(std::move(*pair));
	Log("member " + peer.id + " is reached through the room" + (peer.seal ? "" : ", but has no usable key: not reached"));
}

bool Session::QueueRelayed(Peer &peer, const std::byte *data, size_t size) {
	if (!peer.seal || mRelayFull)
		return false;
	mRelayOut.emplace_back(peer.number, peer.seal->Seal(reinterpret_cast<const uint8_t *>(data), size));
	++peer.messagesSent;
	// One update of the game sends to every member: a frame goes once each relayed member has its datagram
	// (the rest go at the next Tick, a few milliseconds later at most).
	size_t relayedPeers = 0;
	for (auto &[id, p] : mPeers)
		relayedPeers += p.relayed && p.seal;
	size_t distinct = 0;
	for (size_t i = 0; i < mRelayOut.size(); ++i) {
		bool seen = false;
		for (size_t j = 0; j < i && !seen; ++j)
			seen = mRelayOut[j].first == mRelayOut[i].first;
		distinct += !seen;
	}
	if (distinct >= relayedPeers || mRelayOut.size() >= kFrameMaxEntries)
		FlushRelayed();
	return true;
}

void Session::FlushRelayed() {
	if (mRelayOut.empty())
		return;
	std::vector<std::byte> frame{std::byte(kFrameVersion)};
	for (auto &[number, sealed] : mRelayOut) {
		const uint8_t head[4] = {uint8_t(number >> 8), uint8_t(number), uint8_t(sealed.size() >> 8), uint8_t(sealed.size())};
		for (uint8_t b : head)
			frame.push_back(std::byte(b));
		for (uint8_t b : sealed)
			frame.push_back(std::byte(b));
	}
	mRelayOut.clear();
	mSignal.SendBinary(frame.data(), frame.size());
}

void Session::TakeRelayed(std::vector<std::pair<std::string, std::vector<std::byte>>> &out) {
	while (auto frame = mSignal.NextFrame()) {
		const auto *p = reinterpret_cast<const uint8_t *>(frame->data());
		const size_t n = frame->size();
		if (n < 1 || p[0] != kFrameVersion)
			continue;
		size_t at = 1;
		while (at + 4 <= n) {
			const int number = p[at] << 8 | p[at + 1];
			const size_t length = size_t(p[at + 2]) << 8 | p[at + 3];
			if (at + 4 + length > n)
				break;
			const std::string from = "m" + std::to_string(number);
			auto it = mPeers.find(from);
			if (it != mPeers.end() && it->second.relayed && it->second.seal) {
				if (auto opened = it->second.seal->Open(p + at + 4, length); opened && opened->size() <= kMaxGameMessage) {
					++it->second.messagesReceived;
					out.emplace_back(from, std::vector<std::byte>(reinterpret_cast<const std::byte *>(opened->data()),
					                                              reinterpret_cast<const std::byte *>(opened->data()) + opened->size()));
				}
			}
			at += 4 + length;
		}
	}
}

void Session::Welcome(const Json &welcome) {
	std::lock_guard lock(mMutex);
	mMe = welcome.value("you", "");
	mRoom = welcome.value("room", "");
	if (mConfig.privacy == Privacy::Private && !kRelayPolicyBuilt && !mConfig.unsafeAllowStockPrivate) {
		mStopped = true;
		mFailure = "privacy: this build's ICE library has no relay-only mode";
		Log(mFailure);
		return;
	}
	if (welcome.value("type", "") != "welcome" || !welcome["members"].is_array())
		return;
	for (const auto &member : welcome["members"]) {
		std::string id = member.value("id", "");
		if (!ValidTag(id) || id == mMe)
			continue;
		Peer &peer = mPeers[id];
		peer.id = id;
		peer.name = member.value("name", "");
		peer.addr = member.value("addr", "");
		if (member.value("via", "") == "relay")
			RelayPeer(peer, member);
		else
			mOwedOffers.push_back(id);
	}
	if (Ready())
		for (auto id : std::exchange(mOwedOffers, {}))
			Offer(mPeers[id], 0);
}

bool Session::ValidTag(const std::string &id) {
	if (id.size() < 2 || id.size() > 4 || id[0] != 'm' || id[1] == '0')
		return false;
	for (size_t i = 1; i < id.size(); ++i)
		if (!std::isdigit(static_cast<unsigned char>(id[i])))
			return false;
	return true;
}

bool Session::Handle(const Json &message) {
	Pump();
	bool alive = true;
	{
		std::lock_guard lock(mMutex);
		const std::string type = message.value("type", "");
		if (type == "member") {
			std::string id = message.value("id", "");
			if (ValidTag(id) && id != mMe) {
				Peer &peer = mPeers[id];
				peer.id = id;
				peer.name = message.value("name", "");
				peer.addr = message.value("addr", "");
				Log("member " + id + " (" + peer.name + ") joined");
				if (message.value("via", "") == "relay")
					RelayPeer(peer, message);
			}
		} else if (type == "left") {
			auto it = mPeers.find(message.value("id", ""));
			if (it != mPeers.end()) {
				Log("member " + it->first + " left");
				CloseLater(it->second.link);
				CloseLater(it->second.previous);
				mPeers.erase(it);
			}
		} else if (type == "relay" && message.value("state", "") == "full") {
			// the day's relay budget is spent: nothing more goes through the room
			mRelayFull = true;
			mRelayOut.clear();
			Log("the room's relay is full for today: members reached through it are not");
		} else if (type == "relay") {
			Relay(message);
		} else if (type == "signal") {
			const std::string from = message.value("from", "");
			auto it = mPeers.find(from);
			if (it != mPeers.end() && message.contains("data") && message["data"].is_object()) {
				if (!Ready()) {
					if (!mStopped && it->second.waiting.size() < kMaxWaitingSignals)
						it->second.waiting.push_back(message["data"]);
				} else {
					Signal(from, message["data"]);
				}
			}
		} else if (type == "error") {
			mFailure = "closed: " + message.value("reason", "unknown");
			Log(mFailure);
			mStopped = true;
			alive = false;
		}
		if (mStopped) {
			for (auto &[id, peer] : mPeers) {
				CloseLater(peer.link);
				CloseLater(peer.previous);
			}
			mPeers.clear();
		}
	}
	CloseWaiting();
	return alive;
}

void Session::Relay(const Json &message) {
	if (mConfig.privacy != Privacy::Private) {
		Log("relay credentials offered to a Direct member: ignored");
		return;
	}
	if (message.contains("error")) {
		const std::string error = message.value("error", "");
		mRenewAsked = false;
		if (mRelayServers.empty()) {
			mFailure = "relay: " + error;
			Log("no relay for this member (" + error + "): Private Connection cannot connect");
		} else {
			mRenewAt = Clock::now() + kRenewRetry;
			Log("relay renewal refused (" + error + "); the current credentials stay");
		}
		return;
	}
	auto servers = TurnServers(message.value("iceServers", Json::array()));
	if (servers.empty()) {
		Log("relay message without a usable TURN server: ignored");
		return;
	}
	const bool renewal = !mRelayServers.empty();
	mRelayServers = std::move(servers);
	mRenewAsked = false;
	const auto expiresAt = std::chrono::milliseconds(message.value("expiresAt", int64_t(0)));
	const auto left = expiresAt - std::chrono::duration_cast<std::chrono::milliseconds>(
	                                  std::chrono::system_clock::now().time_since_epoch());
	const auto lead = std::min<std::chrono::milliseconds>(kRenewLead, left / 2);
	mRenewAt = Clock::now() + std::max<std::chrono::milliseconds>(left - lead, std::chrono::seconds(30));
	mFailure.clear();
	Log(std::string(renewal ? "relay credentials renewed" : "relay credentials received") + ", " +
	    std::to_string(std::chrono::duration_cast<std::chrono::seconds>(left).count()) + " s left");
	if (renewal) {
		Redial();
		return;
	}
	for (auto id : std::exchange(mOwedOffers, {}))
		if (auto it = mPeers.find(id); it != mPeers.end())
			Offer(it->second, 0);
	for (auto &[id, peer] : mPeers)
		for (auto &data : std::exchange(peer.waiting, {}))
			Signal(id, data);
}

void Session::Tick() {
	Pump();
	std::vector<std::pair<std::string, std::vector<std::byte>>> relayed;
	DataCallback callback;
	{
		std::lock_guard lock(mMutex);
		FlushRelayed();
		TakeRelayed(relayed);
		callback = mOnData;
	}
	if (callback)
		for (auto &[from, data] : relayed)
			callback(from, data.data(), data.size());
	{
		std::lock_guard lock(mMutex);
		if (mConfig.privacy == Privacy::Private && !mRelayServers.empty() && !mStopped && !mRenewAsked &&
		    Clock::now() >= mRenewAt) {
			mRenewAsked = true;
			mRenewAt = Clock::now() + kRenewRetry;
			mSignal.Send({{"type", "relay"}});
			Log("asking for new relay credentials");
		}
	}
	CloseWaiting();
}

void Session::Redial() {
	{
		std::lock_guard lock(mMutex);
		if (Ready())
			for (auto &[id, peer] : mPeers) {
				int gen = peer.link ? peer.link->gen + 1 : 0;
				++peer.redials;
				Offer(peer, gen);
			}
	}
	CloseWaiting();
}

void Session::Offer(Peer &peer, int gen) {
	if (auto link = MakeLink(peer, gen, true)) {
		rtc::DataChannelInit init;
		init.reliability.unordered = true;
		init.reliability.maxRetransmits = 0;
		link->channel = link->pc->createDataChannel("game", init); // starts the offer
		Watch(link->channel, peer.id, gen);
		Log("offering to " + peer.id + " (gen " + std::to_string(gen) + ")");
	}
}

std::shared_ptr<Session::Link> Session::MakeLink(Peer &peer, int gen, bool offerer) {
	if (!Ready())
		return nullptr;
	rtc::Configuration config;
	if (mConfig.privacy == Privacy::Private) {
		config.iceTransportPolicy = rtc::TransportPolicy::Relay;
		config.iceServers = mRelayServers;
	} else {
		for (const auto &url : mConfig.stunServers)
			config.iceServers.emplace_back(url);
	}
	if (!mConfig.bindAddress.empty())
		config.bindAddress = mConfig.bindAddress;
	if (mConfig.portBegin) {
		config.portRangeBegin = mConfig.portBegin;
		config.portRangeEnd = mConfig.portEnd ? mConfig.portEnd : mConfig.portBegin;
	}
	config.maxMessageSize = kMaxGameMessage * 4;

	auto link = std::make_shared<Link>();
	link->gen = gen;
	link->offerer = offerer;
	link->pc = std::make_shared<rtc::PeerConnection>(config);
	std::weak_ptr<Session> weak = weak_from_this();
	const std::string id = peer.id;
	link->pc->onLocalDescription([weak, id, gen](rtc::Description description) {
		if (auto self = weak.lock())
			self->Post([s = self.get(), id, gen, type = description.typeString(), sdp = std::string(description)] {
				s->LocalDescription(id, gen, type, sdp);
			});
	});
	link->pc->onLocalCandidate([weak, id, gen](rtc::Candidate candidate) {
		if (auto self = weak.lock())
			self->Post([s = self.get(), id, gen, line = candidate.candidate(), mid = candidate.mid()] {
				s->LocalCandidate(id, gen, line, mid);
			});
	});
	link->pc->onStateChange([weak, id, gen](rtc::PeerConnection::State state) {
		auto self = weak.lock();
		if (!self)
			return;
		if (state == rtc::PeerConnection::State::Connected)
			self->Post([s = self.get(), id, gen] { s->Connected(id, gen); });
		else if (state == rtc::PeerConnection::State::Failed)
			self->Post([s = self.get(), id, gen] {
				s->Log("connection to " + id + " (gen " + std::to_string(gen) + ") failed");
			});
	});
	if (!offerer) {
		link->pc->onDataChannel([weak, id, gen](std::shared_ptr<rtc::DataChannel> channel) {
			auto self = weak.lock();
			if (!self)
				return;
			if (channel->label() != "game") {
				channel->close();
				return;
			}
			self->Watch(channel, id, gen); // at once, so its opening is not missed
			self->Post([s = self.get(), id, gen, channel] {
				auto it = s->mPeers.find(id);
				Link *link = it == s->mPeers.end() ? nullptr : s->Find(it->second, gen);
				if (!link || link->channel) {
					channel->close();
					return;
				}
				link->channel = channel;
			});
		});
	}
	Adopt(peer, link);
	return link;
}

// The new link becomes the peer's newest; an open one stays as `previous` until the new one opens.
void Session::Adopt(Peer &peer, std::shared_ptr<Link> link) {
	if (peer.link && peer.link->open) {
		CloseLater(peer.previous);
		peer.previous = peer.link;
	} else {
		CloseLater(peer.link);
	}
	peer.link = std::move(link);
}

Session::Link *Session::Find(Peer &peer, int gen) {
	if (peer.link && peer.link->gen == gen)
		return peer.link.get();
	if (peer.previous && peer.previous->gen == gen)
		return peer.previous.get();
	return nullptr;
}

void Session::Watch(const std::shared_ptr<rtc::DataChannel> &channel, const std::string &id, int gen) {
	std::weak_ptr<Session> weak = weak_from_this();
	channel->onOpen([weak, id, gen] {
		if (auto self = weak.lock())
			self->Post([s = self.get(), id, gen] { s->ChannelOpen(id, gen); });
	});
	channel->onMessage([weak, id](rtc::message_variant message) {
		auto self = weak.lock();
		if (!self || !std::holds_alternative<rtc::binary>(message))
			return;
		auto &data = std::get<rtc::binary>(message);
		if (data.empty() || data.size() > kMaxGameMessage)
			return;
		{
			std::lock_guard lock(self->mEventsMutex);
			if (self->mData.size() >= kMaxQueuedDatagrams)
				return;
			self->mData.push_back({id, std::move(data)});
		}
		if (self->mConfig.wake)
			self->mConfig.wake();
	});
}

void Session::Signal(const std::string &from, const Json &data) {
	Peer &peer = mPeers[from];
	const std::string kind = data.value("kind", "");
	const int gen = data.value("gen", -1);
	if (gen < 0)
		return;
	if (kind == "description") {
		const std::string type = data.value("type", "");
		std::string sdp = data.value("sdp", "");
		if (!mConfig.unsafeAllowNamedCandidates)
			sdp = UsableRemoteSdp(sdp, mConfig.maxRemoteCandidates, mConfig.unsafeAllowLoopbackCandidates);
		if (type == "offer") {
			if (peer.link && gen < peer.link->gen)
				return;
			if (peer.link && gen == peer.link->gen) {
				// Both offered at once: the lower member number keeps its own offer.
				if (!peer.link->offerer || peer.link->answered || MemberNumber(mMe) < MemberNumber(from))
					return;
			}
			auto link = MakeLink(peer, gen, false);
			if (!link)
				return;
			try {
				link->pc->setRemoteDescription(rtc::Description(sdp, "offer"));
			} catch (const std::exception &e) {
				Log("offer from " + from + " refused: " + e.what());
			}
		} else if (type == "answer") {
			Link *link = Find(peer, gen);
			if (!link || !link->offerer || link->answered)
				return;
			link->answered = true;
			try {
				link->pc->setRemoteDescription(rtc::Description(sdp, "answer"));
			} catch (const std::exception &e) {
				Log("answer from " + from + " refused: " + e.what());
			}
		}
	} else if (kind == "candidate") {
		Link *link = Find(peer, gen);
		if (!link)
			return;
		std::string line = data.value("candidate", "");
		if (!mConfig.unsafeAllowNamedCandidates) {
			if (!UsableRemoteCandidate(line, mConfig.unsafeAllowLoopbackCandidates)) {
				Log("candidate from " + from + " not used: not a UDP address");
				return;
			}
			if (link->remoteCandidates >= mConfig.maxRemoteCandidates)
				return;
		}
		++link->remoteCandidates;
		try {
			link->pc->addRemoteCandidate(rtc::Candidate(line, data.value("mid", "0")));
		} catch (const std::exception &e) {
			Log("candidate from " + from + " refused: " + e.what());
		}
	}
}

void Session::LocalDescription(const std::string &id, int gen, const std::string &type, std::string sdp) {
	std::lock_guard lock(mMutex);
	if (mStopped)
		return;
	if (mConfig.privacy == Privacy::Private) {
		if (!SdpRelayOnly(sdp))
			return Violation("a description to " + id + " had a candidate that is not the relay's");
		sdp = RelayOnlySdp(sdp);
	}
	mSignal.Send({{"type", "signal"},
	              {"to", id},
	              {"data", {{"kind", "description"}, {"type", type}, {"sdp", sdp}, {"gen", gen}}}});
}

void Session::LocalCandidate(const std::string &id, int gen, std::string candidate, const std::string &mid) {
	std::lock_guard lock(mMutex);
	if (mStopped)
		return;
	if (mConfig.privacy == Privacy::Private) {
		auto relay = RelayCandidate(candidate);
		if (!relay)
			return Violation("a " + CandidateType(candidate) + " candidate was about to go to " + id);
		candidate = *relay;
	}
	mSignal.Send({{"type", "signal"},
	              {"to", id},
	              {"data", {{"kind", "candidate"}, {"candidate", candidate}, {"mid", mid}, {"gen", gen}}}});
}

void Session::Connected(const std::string &id, int gen) {
	std::lock_guard lock(mMutex);
	auto it = mPeers.find(id);
	Link *link = it == mPeers.end() ? nullptr : Find(it->second, gen);
	if (!link)
		return;
	rtc::Candidate local, remote;
	if (!link->pc->getSelectedCandidatePair(&local, &remote))
		return Violation("no selected candidate pair to " + id);
	link->connected = true;
	link->localType = TypeName(local.type());
	link->remoteType = TypeName(remote.type());
	link->localAddress = local.address().value_or("?") + ":" + std::to_string(local.port().value_or(0));
	link->remoteAddress = remote.address().value_or("?") + ":" + std::to_string(remote.port().value_or(0));
	// the types only: a log goes into bug reports, and a Direct member's address is theirs to keep
	// (Report() still has both addresses, for the tests)
	Log("connected to " + id + " (gen " + std::to_string(gen) + "): " + link->localType + " -> " + link->remoteType);
	if (mConfig.privacy == Privacy::Private && local.type() != rtc::Candidate::Type::Relayed)
		Violation("the connection to " + id + " does not go through the relay");
}

void Session::ChannelOpen(const std::string &id, int gen) {
	std::lock_guard lock(mMutex);
	auto it = mPeers.find(id);
	if (it == mPeers.end())
		return;
	Peer &peer = it->second;
	Link *link = Find(peer, gen);
	if (!link || mStopped)
		return;
	link->open = true;
	Log("channel to " + id + " open (gen " + std::to_string(gen) + ")");
	if (peer.link.get() == link && peer.previous) {
		CloseLater(peer.previous); // the new connection carries the game from here
		peer.previous.reset();
	}
}

void Session::Violation(const std::string &what) {
	mFailure = "privacy: " + what;
	Log("PRIVACY CHECK FAILED: " + what + "; every connection is closed");
	mStopped = true;
	for (auto &[id, peer] : mPeers) {
		CloseLater(peer.link);
		CloseLater(peer.previous);
	}
}

size_t Session::Broadcast(const std::byte *data, size_t size) {
	std::lock_guard lock(mMutex);
	size_t sent = 0;
	if (mStopped || size == 0 || size > kMaxGameMessage)
		return 0;
	for (auto &[id, peer] : mPeers) {
		if (peer.relayed) {
			sent += QueueRelayed(peer, data, size);
			continue;
		}
		Link *link = peer.link && peer.link->open ? peer.link.get() : peer.previous && peer.previous->open ? peer.previous.get() : nullptr;
		if (!link || !link->channel)
			continue;
		try {
			if (link->channel->send(data, size)) {
				++peer.messagesSent;
				++sent;
			}
		} catch (const std::exception &) {
		}
	}
	return sent;
}

bool Session::Send(const std::string &to, const std::byte *data, size_t size) {
	std::lock_guard lock(mMutex);
	if (mStopped || size == 0 || size > kMaxGameMessage)
		return false;
	auto it = mPeers.find(to);
	if (it == mPeers.end())
		return false;
	Peer &peer = it->second;
	if (peer.relayed)
		return QueueRelayed(peer, data, size);
	Link *link = peer.link && peer.link->open ? peer.link.get() : peer.previous && peer.previous->open ? peer.previous.get() : nullptr;
	if (!link || !link->channel)
		return false;
	try {
		if (!link->channel->send(data, size))
			return false;
	} catch (const std::exception &) {
		return false;
	}
	++peer.messagesSent;
	return true;
}

std::vector<Member> Session::Members() {
	std::lock_guard lock(mMutex);
	std::vector<Member> members;
	for (auto &[id, peer] : mPeers)
		members.push_back({id, peer.name, peer.addr,
		                   (peer.relayed && peer.seal && !mRelayFull) || (peer.link && peer.link->open) ||
		                       (peer.previous && peer.previous->open)});
	return members;
}

void Session::OnData(DataCallback callback) {
	std::lock_guard lock(mMutex);
	mOnData = std::move(callback);
}

size_t Session::OpenPeers() {
	std::lock_guard lock(mMutex);
	size_t open = 0;
	for (auto &[id, peer] : mPeers)
		if ((peer.relayed && peer.seal && !mRelayFull) || (peer.link && peer.link->open) ||
		    (peer.previous && peer.previous->open))
			++open;
	return open;
}

std::vector<PeerReport> Session::Report() {
	std::lock_guard lock(mMutex);
	std::vector<PeerReport> report;
	for (auto &[id, peer] : mPeers) {
		PeerReport r;
		r.id = id;
		r.name = peer.name;
		r.messagesSent = peer.messagesSent;
		r.messagesReceived = peer.messagesReceived;
		r.redials = peer.redials;
		if (peer.relayed) {
			r.open = peer.seal && !mRelayFull;
			r.localType = r.remoteType = "room";
			report.push_back(r);
			continue;
		}
		Link *link = peer.link && peer.link->open ? peer.link.get() : peer.previous ? peer.previous.get() : peer.link.get();
		if (link) {
			r.gen = link->gen;
			r.open = link->open;
			r.localType = link->localType;
			r.localAddress = link->localAddress;
			r.remoteType = link->remoteType;
			r.remoteAddress = link->remoteAddress;
			r.bytesSent = link->pc->bytesSent();
			r.bytesReceived = link->pc->bytesReceived();
			if (auto rtt = link->pc->rtt())
				r.rttMs = static_cast<int>(rtt->count());
		}
		report.push_back(r);
	}
	return report;
}

void Session::Close() {
	{
		std::lock_guard lock(mMutex);
		mStopped = true;
		for (auto &[id, peer] : mPeers) {
			CloseLater(peer.link);
			CloseLater(peer.previous);
		}
		mPeers.clear();
	}
	CloseWaiting();
}

} // namespace online
