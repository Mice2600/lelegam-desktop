/*
This file is part of Telegram Desktop,
the official desktop application for the Telegram messaging service.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "data/components/local_follows.h"

#include "data/data_channel.h"
#include "data/data_peer.h"
#include "data/data_session.h"
#include "main/main_session.h"
#include "storage/serialize_common.h"
#include "storage/serialize_peer.h"
#include "storage/storage_account.h"

namespace Data {
namespace {

constexpr auto kLimit = 512;

} // namespace

LocalFollows::LocalFollows(not_null<Main::Session*> session)
: _session(session) {
}

LocalFollows::~LocalFollows() = default;

const std::vector<not_null<ChannelData*>> &LocalFollows::list() const {
	_session->local().readLocalFollows();

	return _list;
}

rpl::producer<> LocalFollows::changes() const {
	return _changes.events();
}

bool LocalFollows::contains(not_null<ChannelData*> channel) const {
	_session->local().readLocalFollows();

	return ranges::contains(_list, channel);
}

void LocalFollows::add(not_null<ChannelData*> channel) {
	_session->local().readLocalFollows();

	if (ranges::contains(_list, channel)) {
		return;
	}
	_list.push_back(channel);
	channel->setLocallyFollowed(true);
	_changes.fire({});
	LOG(("LocalFollow: add channel %1, nowFollowed=%2, list=%3"
		).arg(channel->id.value
		).arg(Logs::b(channel->locallyFollowed())
		).arg(_list.size()));

	_session->local().writeLocalFollows();
}

void LocalFollows::remove(not_null<ChannelData*> channel) {
	_session->local().readLocalFollows();

	const auto i = ranges::find(_list, channel);
	const auto wasInList = (i != end(_list));
	if (wasInList) {
		_list.erase(i);
	}
	// Always clear the flag, even if the list and the flag ever desynced — this
	// is the source of truth the whole UI (amIn()) reads, so it must be cleared
	// unconditionally for unfollow to actually take effect.
	channel->setLocallyFollowed(false);
	_changes.fire({});
	LOG(("LocalFollow: remove channel %1, wasInList=%2, nowFollowed=%3, list=%4"
		).arg(channel->id.value
		).arg(Logs::b(wasInList)
		).arg(Logs::b(channel->locallyFollowed())
		).arg(_list.size()));

	// Always persist — even a desynced (flag-set-but-not-in-list) channel must be
	// purged from the stored blob so it is not re-followed on next launch.
	_session->local().writeLocalFollows();
}

QByteArray LocalFollows::serialize() const {
	_session->local().readLocalFollows();

	if (_list.empty()) {
		return {};
	}
	auto size = 2 * sizeof(quint32); // AppVersion, count
	const auto count = std::min(int(_list.size()), kLimit);
	auto &&list = _list | ranges::views::take(count);
	for (const auto &channel : list) {
		size += Serialize::peerSize(channel);
	}
	auto stream = Serialize::ByteArrayWriter(size);
	stream
		<< quint32(AppVersion)
		<< quint32(count);
	for (const auto &channel : list) {
		Serialize::writePeer(stream, channel);
	}
	return std::move(stream).result();
}

void LocalFollows::applyLocal(QByteArray serialized) {
	_list.clear();
	if (serialized.isEmpty()) {
		return;
	}
	auto stream = Serialize::ByteArrayReader(serialized);
	auto streamAppVersion = quint32();
	auto count = quint32();
	stream >> streamAppVersion >> count;
	if (!stream.ok()) {
		return;
	}
	_list.reserve(count);
	for (auto i = 0; i != int(count); ++i) {
		const auto peer = Serialize::readPeer(
			_session,
			streamAppVersion,
			stream);
		const auto channel = (stream.ok() && peer) ? peer->asChannel() : nullptr;
		if (channel) {
			// Re-assert the local-follow marker: writePeer only persists the low
			// 32 flag bits, so LocalFollow (bit 46) is not carried in the blob and
			// must be restored here for amIn() to report the peer as joined.
			channel->setLocallyFollowed(true);
			_list.push_back(channel);
		} else {
			// Keep whatever parsed cleanly rather than dropping the whole set —
			// clearing _list here while flags stay set would desync the two.
			break;
		}
	}
	LOG(("LocalFollow: applyLocal restored %1 follow(s)").arg(_list.size()));
}

} // namespace Data
