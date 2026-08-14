/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

class ChannelData;

namespace Main {
class Session;
} // namespace Main

namespace Data {

// Lelegam: registry of "locally followed" channels/groups. A local follow makes
// a public channel behave as joined in THIS client only (amIn() reports true via
// ChannelDataFlag::LocalFollow, gated by LELEGAM_LOCAL_FOLLOW) WITHOUT any
// server-side membership, so the same account on other Telegram clients never
// shows the peer. The set is persisted per-account with each peer's access_hash
// (Serialize::writePeer, via Storage::Account::writeLocalFollows) so it survives
// restarts and inputChannel() can be rebuilt on launch to fetch history/updates.
class LocalFollows final {
public:
	explicit LocalFollows(not_null<Main::Session*> session);
	~LocalFollows();

	[[nodiscard]] const std::vector<not_null<ChannelData*>> &list() const;
	[[nodiscard]] rpl::producer<> changes() const;

	[[nodiscard]] bool contains(not_null<ChannelData*> channel) const;
	void add(not_null<ChannelData*> channel);
	void remove(not_null<ChannelData*> channel);

	[[nodiscard]] QByteArray serialize() const;
	void applyLocal(QByteArray serialized);

private:
	const not_null<Main::Session*> _session;

	std::vector<not_null<ChannelData*>> _list;
	rpl::event_stream<> _changes;

};

} // namespace Data
