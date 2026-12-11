#include "session.h"

#include <rtc/rtc.hpp>

#include <cctype>
#include <cstdlib>

namespace online {

namespace {

constexpr size_t kMaxQueuedDatagrams = 4096; // beyond this, received data waiting for Tick is dropped

int MemberNumber(const std::string &id) { return id.size() > 1 ? std::atoi(id.c_str() + 1) : 0; }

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
	std::shared_ptr<Link> link;     // the newest connection
	std::shared_ptr<Link> previous; // the open one the game uses while `link` connects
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

bool Session::Ready() const { return !mStopped; }

void Session::Welcome(const Json &welcome) {
	std::lock_guard lock(mMutex);
	mMe = welcome.value("you", "");
	mRoom = welcome.value("room", "");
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
			}
		} else if (type == "left") {
			auto it = mPeers.find(message.value("id", ""));
			if (it != mPeers.end()) {
				Log("member " + it->first + " left");
				CloseLater(it->second.link);
				CloseLater(it->second.previous);
				mPeers.erase(it);
			}
		} else if (type == "signal") {
			const std::string from = message.value("from", "");
			auto it = mPeers.find(from);
			if (it != mPeers.end() && message.contains("data") && message["data"].is_object() && Ready())
				Signal(from, message["data"]);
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

void Session::Tick() {
	Pump();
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
	for (const auto &url : mConfig.stunServers)
		config.iceServers.emplace_back(url);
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
	mSignal.Send({{"type", "signal"},
	              {"to", id},
	              {"data", {{"kind", "description"}, {"type", type}, {"sdp", sdp}, {"gen", gen}}}});
}

void Session::LocalCandidate(const std::string &id, int gen, std::string candidate, const std::string &mid) {
	std::lock_guard lock(mMutex);
	if (mStopped)
		return;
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
		members.push_back({id, peer.name, peer.addr, (peer.link && peer.link->open) || (peer.previous && peer.previous->open)});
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
		if ((peer.link && peer.link->open) || (peer.previous && peer.previous->open))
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
