// A game's mesh of peer connections (libdatachannel), formed through the signalling server.
//
// Every member connects to every other: a newcomer offers to each member already in, and members
// answer. Each connection carries one data channel, unordered with no retransmits, so it behaves
// like the game's own UDP. Private members connect through the relay only (libjuice's relay policy,
// checked again here at run time); Direct members connect peer to peer. A Private member with no
// relay credentials does not connect: it is never moved to Direct.
//
// Threads: libdatachannel's callbacks only queue what happened. Everything else, connections made
// and closed, signals sent and received data handed over, happens on the thread that calls Handle
// and Tick (the game's network thread), so a callback never waits for that thread.
#pragma once

#include "privacy.h"
#include "relay_seal.h"
#include "signal_client.h"

#include <chrono>
#include <cstddef>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace rtc {
class PeerConnection;
class DataChannel;
struct IceServer;
} // namespace rtc

namespace online {

// The largest message a peer may send; game datagrams are far smaller.
inline constexpr size_t kMaxGameMessage = 1200;

struct SessionConfig {
	Privacy privacy = Privacy::Private;
	std::vector<std::string> stunServers; // Direct only, "stun:host:port"
	std::string bindAddress;              // the address the transport's sockets bind to (empty: any)
	uint16_t portBegin = 0;               // this PC's UDP ports for the transport (0: any)
	uint16_t portEnd = 0;
	size_t maxRemoteCandidates = 16;
	// Called from libdatachannel's threads whenever something waits for Tick (data in, a connection
	// opened): a game's network thread can sleep until then. Quick, and it calls nothing here.
	std::function<void()> wake;
	// This member's key for the room's relay (relay_seal.h), whose public half went with host or join.
	// Members the room says to reach "via relay" get no WebRTC connection: their datagrams are sealed
	// and go through the room's socket. Without a key, such a member cannot be reached.
	std::shared_ptr<const SealKey> sealKey;

	// The leak test's negative controls only. A game never sets these.
	bool unsafeAllowStockPrivate = false;   // Private on a build without the relay policy
	bool unsafeAllowNamedCandidates = false; // let peers' candidate names be looked up
	bool unsafeAllowLoopbackCandidates = false; // every test player on 127.0.0.1
};

// Another member of the game: its tag in the room, nickname and stand-in address (signal/src/limits.ts
// validStandIn), as the server gave them.
struct Member {
	std::string id;
	std::string name;
	std::string addr;
	bool open = false; // its connection carries data now
};

struct PeerReport {
	std::string id;
	std::string name;
	int gen = -1;
	bool open = false;
	std::string localType, localAddress, remoteType, remoteAddress;
	uint64_t messagesSent = 0, messagesReceived = 0;
	uint64_t bytesSent = 0, bytesReceived = 0; // data channel payload bytes (libdatachannel's count)
	int rttMs = -1;
	int redials = 0;
};

class Session : public std::enable_shared_from_this<Session> {
public:
	using DataCallback = std::function<void(const std::string &from, const std::byte *data, size_t size)>;

	// welcome: the server's "hosted" or "welcome" message.
	static std::shared_ptr<Session> Create(SignalClient &signal, SessionConfig config, const Json &welcome);
	~Session();

	// One message from the server. False once the session is over (the room closed, or this member
	// was removed).
	bool Handle(const Json &message);
	// What the connections did since the last call, received data included, and relay renewal.
	// Call often: received data is handed to the OnData callback from here.
	void Tick();
	// New connections to every peer; the old ones carry the game until the new ones open.
	void Redial();
	// Sends to every peer with an open channel; returns how many.
	size_t Broadcast(const std::byte *data, size_t size);
	// Sends to one peer (its tag); false when its channel is not open or the message is too big.
	bool Send(const std::string &to, const std::byte *data, size_t size);
	// The other members, as last heard.
	std::vector<Member> Members();
	void OnData(DataCallback callback);
	void Close();

	const std::string &Me() const { return mMe; }
	size_t OpenPeers();
	std::vector<PeerReport> Report();
	// Why this member stopped connecting, if it did: "privacy: ...", "relay: ...", "closed: ...".
	std::string Failure();
	std::vector<std::string> TakeLog();

private:
	struct Link;
	struct Peer;
	using Clock = std::chrono::steady_clock;

	Session(SignalClient &signal, SessionConfig config);
	void Welcome(const Json &welcome);
	bool Ready() const; // can make connections (Direct, or Private with relay credentials)
	void Relay(const Json &message);
	void Signal(const std::string &from, const Json &data);
	void Offer(Peer &peer, int gen);
	std::shared_ptr<Link> MakeLink(Peer &peer, int gen, bool offerer);
	void Adopt(Peer &peer, std::shared_ptr<Link> link);
	Link *Find(Peer &peer, int gen);
	void Watch(const std::shared_ptr<rtc::DataChannel> &channel, const std::string &id, int gen);
	void LocalDescription(const std::string &id, int gen, const std::string &type, std::string sdp);
	void LocalCandidate(const std::string &id, int gen, std::string candidate, const std::string &mid);
	void Connected(const std::string &id, int gen);
	void ChannelOpen(const std::string &id, int gen);
	void Violation(const std::string &what);
	void Post(std::function<void()> event);
	void Pump();
	void CloseLater(const std::shared_ptr<Link> &link);
	void CloseWaiting();
	void Log(std::string line);
	static bool ValidTag(const std::string &id);
	// The room's relay: a member to reach through it, a sealed datagram queued for it, the frame sent,
	// and the frames that came in handed to OnData.
	void RelayPeer(Peer &peer, const Json &member);
	bool QueueRelayed(Peer &peer, const std::byte *data, size_t size);
	void FlushRelayed();
	void TakeRelayed(std::vector<std::pair<std::string, std::vector<std::byte>>> &out);

	SignalClient &mSignal;
	SessionConfig mConfig;
	std::recursive_mutex mMutex;
	std::string mMe;
	std::map<std::string, Peer> mPeers;
	std::vector<std::string> mOwedOffers;
	std::vector<rtc::IceServer> mRelayServers;
	Clock::time_point mRenewAt{};
	bool mRenewAsked = false;
	bool mStopped = false;
	std::string mRoom;
	bool mRelayFull = false;
	// Sealed datagrams for members reached through the room, waiting to go as one frame.
	std::vector<std::pair<int, std::vector<uint8_t>>> mRelayOut;
	std::string mFailure;
	std::vector<std::string> mLog;
	DataCallback mOnData;
	// Connections to close outside the lock, on the caller's thread (Handle, Tick, Redial, Close).
	std::vector<std::shared_ptr<rtc::PeerConnection>> mClosing;
	// What libdatachannel's threads report, for Pump. Never held while calling libdatachannel.
	struct Datagram {
		std::string from;
		std::vector<std::byte> data;
	};
	std::mutex mEventsMutex;
	std::vector<std::function<void()>> mEvents;
	std::deque<Datagram> mData;
};

} // namespace online
