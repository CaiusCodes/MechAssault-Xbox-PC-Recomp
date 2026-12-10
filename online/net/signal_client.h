// The game's side of the signalling server (online/signal): one WebSocket, JSON messages in a queue.
#pragma once

#include <chrono>
#include <condition_variable>
#include <functional>
#include <deque>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

namespace rtc {
class WebSocket;
}

namespace online {

using Json = nlohmann::json;
using Millis = std::chrono::milliseconds;

// The server's protocol and limits the client keeps to (signal/src/limits.ts).
inline constexpr const char *kProtocol = "v1";
inline constexpr size_t kMaxServerMessage = 64 * 1024;
// Binary frames from the room's relay (signal/src/wsrelay.ts) waiting for the session: beyond this, new ones drop.
inline constexpr size_t kMaxWaitingFrames = 1024;

std::string UrlEncode(const std::string &text);

// Who is calling, sent with every connection to the server.
struct ClientIdentity {
	// The game and its version ("MechAssault-Recomp/0.7.2"). Cloudflare turns away clients that name
	// no application before the server runs.
	std::string product = "recomp-online";
	// The player's guest key (NewGuestKey), kept by the game between runs. The server derives a
	// stable guest id from it, so a player who drops can take their seat back; it never sees a name,
	// an account or a password. Empty: none.
	std::string guestKey;
	// The game's online build: raised by each update that fixes a hole in its network code. The server
	// turns away builds below its MIN_BUILD, so copies that still have the hole meet nobody. 0: none sent.
	int build = 0;
};

// A new guest key: 32 random bytes, base64url without padding (43 characters).
std::string NewGuestKey();
// A new stand-in address, "10.x.y.z" at random (z from 1 to 254): what this PC's game uses as its own
// address in a game over the internet, and what the other players' games see for it.
std::string NewStandIn();
// Whether text is a guest key as NewGuestKey makes them.
bool ValidGuestKey(const std::string &text);

class SignalClient {
public:
	// Opens a WebSocket to url: wss:// (the server's certificate checked against TrustedRoots), or
	// ws:// to this PC only (the local test server). Any other URL closes at once. wake, if given, is
	// called from the socket's thread when a message comes or the socket opens or closes.
	explicit SignalClient(const std::string &url, const ClientIdentity &identity = {},
	                      std::function<void()> wake = {});
	~SignalClient();
	SignalClient(const SignalClient &) = delete;
	SignalClient &operator=(const SignalClient &) = delete;

	// The next message from the server, or nothing when none came in time or the socket closed with
	// none left.
	std::optional<Json> Next(Millis timeout);
	bool Send(const Json &message);
	// The room's relay (signal/src/wsrelay.ts): a binary frame out, and the next one in (never waits).
	bool SendBinary(const std::byte *data, size_t size);
	std::optional<std::vector<std::byte>> NextFrame();
	bool Open() const;
	bool Closed() const;
	void Close();

private:
	std::shared_ptr<rtc::WebSocket> mSocket;
	std::function<void()> mWake;
	mutable std::mutex mMutex;
	std::condition_variable mChanged;
	std::deque<Json> mQueue;
	std::deque<std::vector<std::byte>> mFrames;
	bool mOpen = false;
	bool mClosed = false;
};

// The server's one answer to url (info, games): it sends one message and closes.
std::optional<Json> Snapshot(const std::string &url, Millis timeout, const ClientIdentity &identity = {});

// Whether url is one SignalClient connects to (see its constructor).
bool AllowedServerUrl(const std::string &url);

} // namespace online
