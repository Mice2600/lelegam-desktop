/*
Lelegam fork — Reader Mode: the local MTProto responder. See reader_responder.h.
*/
#include "lelegam/reader/reader_responder.h"

#include "base/flat_set.h"
#include "base/unixtime.h"
#include "lelegam/reader/reader_pack.h"
#include "lelegam/reader/reader_tl.h"
#include "mtproto/core_types.h" // qs(MTPstring) for search query text.
#include "mtproto/details/mtproto_serialized_request.h"
#include "mtproto/mtp_instance.h"

namespace Lelegam::Reader {
namespace {

using MTP::details::SerializedRequest;

// The method id is the first int of the request body, right after the MTProto
// message header. Requests are stored unwrapped, so this is the real method
// even when the session would have sent it inside invokeWithLayer.
[[nodiscard]] mtpTypeId MethodId(const SerializedRequest &request) {
	constexpr auto position = SerializedRequest::kMessageBodyPosition;
	const auto &buffer = *request;
	return (buffer.size() > position)
		? mtpTypeId(buffer[position])
		: mtpTypeId(0);
}

// A cursor onto a request body positioned just after the method constructor, so
// the first field can be read out. `from` is null if the body is too short.
struct BodyCursor {
	const mtpPrime *from = nullptr;
	const mtpPrime *end = nullptr;
};

[[nodiscard]] BodyCursor FieldsOf(const SerializedRequest &request) {
	constexpr auto position = SerializedRequest::kMessageBodyPosition;
	const auto &buffer = *request;
	if (buffer.size() <= position) {
		return {};
	}
	return {
		buffer.constData() + position + 1, // skip method cons
		buffer.constData() + buffer.size(),
	};
}

template <typename Type>
[[nodiscard]] mtpBuffer Serialize(const Type &value) {
	return SerializeToBuffer(value);
}

template <typename Type>
[[nodiscard]] QVector<Type> ToQVector(const std::vector<Type> &from) {
	auto result = QVector<Type>();
	result.reserve(int(from.size()));
	for (const auto &value : from) {
		result.push_back(value);
	}
	return result;
}

[[nodiscard]] int32 MessageIdOf(const MTPMessage &message) {
	return message.match([](const auto &data) {
		return int32(data.vid().v);
	});
}

[[nodiscard]] UserId UserIdOf(const MTPUser &user) {
	return user.match([](const MTPDuser &data) {
		return UserId(data.vid().v);
	}, [](const MTPDuserEmpty &data) {
		return UserId(data.vid().v);
	});
}

[[nodiscard]] MTPupdates_State EmptyState() {
	return MTP_updates_state(
		MTP_int(1), // pts
		MTP_int(1), // qts
		MTP_int(base::unixtime::now()),
		MTP_int(1), // seq
		MTP_int(0)); // unread_count
}

[[nodiscard]] MTPPeerNotifySettings DefaultNotifySettings() {
	using Flags = MTPDpeerNotifySettings::Flags;
	return MTP_peerNotifySettings(
		MTP_flags(Flags(0)),
		MTPBool(), MTPBool(), MTPint(),
		MTPNotificationSound(), MTPNotificationSound(), MTPNotificationSound(),
		MTPBool(), MTPBool(),
		MTPNotificationSound(), MTPNotificationSound(), MTPNotificationSound());
}

[[nodiscard]] MTPPeer BuildPeer(PeerId peerId) {
	if (peerIsUser(peerId)) {
		return MTP_peerUser(MTP_long(peerToUser(peerId).bare));
	} else if (peerIsChannel(peerId)) {
		return MTP_peerChannel(MTP_long(peerToChannel(peerId).bare));
	}
	return MTP_peerChat(MTP_long(peerToChat(peerId).bare));
}

[[nodiscard]] PeerId PeerIdFromInputPeer(
		const MTPInputPeer &peer,
		PeerId selfPeerId) {
	auto result = PeerId(0);
	peer.match([&](const MTPDinputPeerUser &data) {
		result = peerFromUser(UserId(data.vuser_id().v));
	}, [&](const MTPDinputPeerChat &data) {
		result = peerFromChat(ChatId(data.vchat_id().v));
	}, [&](const MTPDinputPeerChannel &data) {
		result = peerFromChannel(ChannelId(data.vchannel_id().v));
	}, [&](const MTPDinputPeerSelf &) {
		result = selfPeerId;
	}, [&](const auto &) {
	});
	return result;
}

// Reads the leading InputPeer of a request (getHistory, getPeerDialogs entries)
// and turns it into the PeerId keying our pack.
[[nodiscard]] PeerId ReadPeer(
		const SerializedRequest &request,
		PeerId selfPeerId) {
	const auto cursor = FieldsOf(request);
	if (!cursor.from) {
		return PeerId(0);
	}
	auto from = cursor.from;
	auto peer = MTPInputPeer();
	if (!peer.read(from, cursor.end)) {
		return PeerId(0);
	}
	return PeerIdFromInputPeer(peer, selfPeerId);
}

[[nodiscard]] mtpBuffer BuildDialogs(const LoadedPack &pack) {
	auto dialogs = QVector<MTPDialog>();
	auto topMessages = QVector<MTPMessage>();
	dialogs.reserve(int(pack.dialogs().size()));
	for (const auto &dialog : pack.dialogs()) {
		dialogs.push_back(MTP_dialog(
			MTP_flags(MTPDdialog::Flags(0)),
			BuildPeer(dialog.peerId),
			MTP_int(dialog.topMessageId),
			// Everything is "read", so the client loads from the latest instead
			// of hunting for a first-unread message.
			MTP_int(dialog.topMessageId), // read_inbox_max_id
			MTP_int(dialog.topMessageId), // read_outbox_max_id
			MTP_int(0), // unread_count
			MTP_int(0), // unread_mentions_count
			MTP_int(0), // unread_reactions_count
			DefaultNotifySettings(),
			MTP_int(0), // pts (flag unset)
			MTPDraftMessage(), // draft (flag unset)
			MTP_int(0), // folder_id (flag unset)
			MTP_int(0))); // ttl_period (flag unset)
		for (const auto &message : dialog.messages) {
			if (MessageIdOf(message) == dialog.topMessageId) {
				topMessages.push_back(message);
				break;
			}
		}
	}
	return Serialize(MTP_messages_dialogs(
		MTP_vector<MTPDialog>(dialogs),
		MTP_vector<MTPMessage>(topMessages),
		MTP_vector<MTPChat>(ToQVector(pack.chats())),
		MTP_vector<MTPUser>(ToQVector(pack.users()))));
}

// messages.getHistory#4423e6c5 peer:InputPeer offset_id:int offset_date:int
// add_offset:int limit:int max_id:int min_id:int hash:long. tdesktop pages the
// history, so we MUST honour the window — returning everything every time makes
// the client loop forever asking for "older than the oldest" (which pins the
// scroll). Fields are read straight from the buffer.
struct HistoryQuery {
	int32 offsetId = 0;
	int32 addOffset = 0;
	int32 limit = 0;
};

[[nodiscard]] HistoryQuery ReadHistoryQuery(const SerializedRequest &request) {
	auto result = HistoryQuery();
	const auto cursor = FieldsOf(request);
	auto from = cursor.from;
	if (!from) {
		return result;
	}
	auto peer = MTPInputPeer();
	if (!peer.read(from, cursor.end) || from + 4 > cursor.end) {
		return result;
	}
	result.offsetId = int32(from[0]);
	// from[1] is offset_date.
	result.addOffset = int32(from[2]);
	result.limit = int32(from[3]);
	return result;
}

[[nodiscard]] mtpBuffer BuildHistory(
		const LoadedPack &pack,
		PeerId peerId,
		const SerializedRequest &request) {
	const auto query = ReadHistoryQuery(request);

	// Newest-first, as getHistory returns.
	auto all = QVector<MTPMessage>();
	if (const auto dialog = pack.dialogFor(peerId)) {
		all.reserve(int(dialog->messages.size()));
		for (auto i = dialog->messages.rbegin(); i != dialog->messages.rend();
				++i) {
			all.push_back(*i);
		}
	}
	const auto total = all.size();

	// Anchor: first message strictly older than offset_id (or the newest when
	// offset_id is 0). add_offset shifts the window towards newer messages.
	auto anchor = 0;
	if (query.offsetId > 0) {
		while (anchor < total && MessageIdOf(all[anchor]) >= query.offsetId) {
			++anchor;
		}
	}
	const auto start = std::clamp(anchor + query.addOffset, 0, total);
	const auto take = (query.limit > 0) ? query.limit : total;

	auto window = QVector<MTPMessage>();
	for (auto i = start; i < total && window.size() < take; ++i) {
		window.push_back(all[i]);
	}

	// messagesSlice carries the true total count, so the client pages correctly
	// and stops — an empty window means "nothing more in this direction".
	using Flags = MTPDmessages_messagesSlice::Flags;
	return Serialize(MTP_messages_messagesSlice(
		MTP_flags(Flags(0)),
		MTP_int(total), // count
		MTP_int(0), // next_rate (flag unset)
		MTP_int(0), // offset_id_offset (flag unset)
		MTPSearchPostsFlood(), // search_flood (flag unset)
		MTP_vector<MTPMessage>(window),
		MTP_vector<MTPForumTopic>(),
		MTP_vector<MTPChat>(ToQVector(pack.chats())),
		MTP_vector<MTPUser>(ToQVector(pack.users()))));
}

// messages.search#29ee847a flags:# peer:InputPeer q:string ... — the peer comes
// AFTER the flags int here (unlike getHistory), so we skip flags first. We only
// need the query text; matches are returned in full as messages.messages so the
// client treats them as the complete set and does not page (paging would loop).
[[nodiscard]] mtpBuffer BuildSearch(
		const LoadedPack &pack,
		const SerializedRequest &request) {
	auto q = QString();
	auto peerId = PeerId(0);
	const auto cursor = FieldsOf(request);
	if (auto from = cursor.from) {
		if (from < cursor.end) {
			++from; // flags:#
			auto peer = MTPInputPeer();
			auto query = MTPstring();
			if (peer.read(from, cursor.end)
				&& query.read(from, cursor.end)) {
				peerId = PeerIdFromInputPeer(peer, pack.selfPeerId());
				q = qs(query).trimmed();
			}
		}
	}

	auto matches = QVector<MTPMessage>();
	if (!q.isEmpty() && peerId) {
		if (const auto dialog = pack.dialogFor(peerId)) {
			// Newest-first, as search returns.
			for (auto i = dialog->messages.rbegin();
					i != dialog->messages.rend();
					++i) {
				const auto &message = *i;
				auto text = QString();
				message.match([&](const MTPDmessage &data) {
					text = qs(data.vmessage());
				}, [&](const auto &) {
				});
				if (text.contains(q, Qt::CaseInsensitive)) {
					matches.push_back(message);
				}
			}
		}
	}

	return Serialize(MTP_messages_messages(
		MTP_vector<MTPMessage>(matches),
		MTP_vector<MTPForumTopic>(),
		MTP_vector<MTPChat>(ToQVector(pack.chats())),
		MTP_vector<MTPUser>(ToQVector(pack.users()))));
}

// upload.getFile#be5335be flags:# ... location:InputFileLocation offset:long
// limit:int. Reads what we need straight from the buffer: the method's fields
// are private, so there is no generated getter to lean on.
[[nodiscard]] mtpBuffer BuildFile(
		const LoadedPack &pack,
		const SerializedRequest &request) {
	const auto refuse = [] {
		return Serialize(MTP_rpc_error(
			MTP_int(400),
			MTP_string("FILE_UNAVAILABLE_IN_ARCHIVE")));
	};
	const auto cursor = FieldsOf(request);
	if (!cursor.from) {
		return refuse();
	}
	auto from = cursor.from;
	++from; // flags (no optional field carries data)
	auto location = MTPInputFileLocation();
	if (!location.read(from, cursor.end) || from + 3 > cursor.end) {
		return refuse();
	}
	// offset is a TL long: two little-endian int32 primes, low then high.
	const auto offset = int64(quint64(quint32(from[0]))
		| (quint64(quint32(from[1])) << 32));
	const auto limit = int32(from[2]);

	// A photo/document location keys the media store; a peer-photo location
	// keys the avatar store. Anything else, we do not have.
	const auto bytes = [&] {
		const auto key = MediaKeyOf(location);
		if (key.valid) {
			return pack.mediaBytes(key.id, key.thumbSize);
		}
		auto peerId = PeerId(0);
		location.match([&](const MTPDinputPeerPhotoFileLocation &data) {
			peerId = PeerIdFromInputPeer(data.vpeer(), pack.selfPeerId());
		}, [&](const auto &) {
		});
		return peerId ? pack.avatarBytes(peerId) : QByteArray();
	}();
	if (bytes.isEmpty() || offset < 0 || offset > bytes.size()) {
		// A reader can only serve what the export baked in. If a file is genuinely
		// absent, report it (with the id, so it is diagnosable) and fail cleanly
		// rather than leaving the client to spin — the cure is to re-export.
		if (bytes.isEmpty()) {
			const auto key = MediaKeyOf(location);
			if (key.valid) {
				LOG(("Reader: media %1 (size '%2') is not in this archive; "
					"re-export to include it."
					).arg(key.id
					).arg(QString::fromLatin1(key.thumbSize)));
			}
		}
		return refuse();
	}
	const auto take = (limit > 0)
		? std::min<int64>(limit, bytes.size() - offset)
		: (bytes.size() - offset);
	return Serialize(MTP_upload_file(
		MTP_storage_fileUnknown(),
		MTP_int(0), // mtime
		MTP_bytes(bytes.mid(int(offset), int(take)))));
}

[[nodiscard]] mtpBuffer BuildUsers(
		const LoadedPack &pack,
		const SerializedRequest &request) {
	auto wantSelf = false;
	auto wanted = base::flat_set<BareId>();
	const auto cursor = FieldsOf(request);
	if (cursor.from) {
		auto from = cursor.from;
		auto ids = MTPVector<MTPInputUser>();
		if (ids.read(from, cursor.end)) {
			for (const auto &input : ids.v) {
				input.match([&](const MTPDinputUserSelf &) {
					wantSelf = true;
				}, [&](const MTPDinputUser &data) {
					wanted.emplace(data.vuser_id().v);
				}, [&](const auto &) {
				});
			}
		}
	}
	auto result = QVector<MTPUser>();
	for (const auto &user : pack.users()) {
		const auto id = UserIdOf(user);
		const auto isSelf = (peerFromUser(id) == pack.selfPeerId());
		if ((wantSelf && isSelf) || wanted.contains(id.bare)) {
			result.push_back(user);
		}
	}
	if (result.isEmpty()) {
		if (const auto self = pack.selfUser()) {
			result.push_back(*self);
		}
	}
	return Serialize(MTP_vector<MTPUser>(result));
}

// Answered from the loaded archive. Null when there is no pack (dev boot with
// -readermode and no -readerpack) or the method is not archive-backed, so the
// canned answers below still apply.
[[nodiscard]] std::optional<mtpBuffer> AnswerFromPack(
		mtpTypeId method,
		const SerializedRequest &request) {
	const auto &pack = CurrentPack();
	if (!pack.loaded()) {
		return std::nullopt;
	}
	switch (method) {
	case mtpc_messages_getDialogs:
		return BuildDialogs(pack);
	case mtpc_messages_getHistory:
		return BuildHistory(
			pack,
			ReadPeer(request, pack.selfPeerId()),
			request);
	case mtpc_messages_search:
		return BuildSearch(pack, request);
	case mtpc_users_getUsers:
		return BuildUsers(pack, request);
	case mtpc_upload_getFile:
		return BuildFile(pack, request);
	}
	return std::nullopt;
}

// Requests the client fires on the way up that have no archive content behind
// them. Answering them keeps startup quiet; anything missing here simply shows
// up in the trace log below and can be added when it matters.
[[nodiscard]] std::optional<mtpBuffer> Answer(mtpTypeId method) {
	switch (method) {
	case mtpc_help_getAppConfig:
		return Serialize(MTP_help_appConfigNotModified());
	case mtpc_help_getCountriesList:
		return Serialize(MTP_help_countriesListNotModified());
	case mtpc_help_getPeerColors:
	case mtpc_help_getPeerProfileColors:
		return Serialize(MTP_help_peerColorsNotModified());
	case mtpc_help_getPromoData:
		return Serialize(MTP_help_promoDataEmpty(
			MTP_int(base::unixtime::now() + 86400)));
	case mtpc_help_getNearestDc:
		return Serialize(MTP_nearestDc(MTP_string(), MTP_int(2), MTP_int(2)));
	case mtpc_messages_getAvailableReactions:
		return Serialize(MTP_messages_availableReactionsNotModified());
	case mtpc_messages_getEmojiGroups:
	case mtpc_messages_getEmojiStickerGroups:
		return Serialize(MTP_messages_emojiGroupsNotModified());
	case mtpc_messages_getAttachMenuBots:
		return Serialize(MTP_attachMenuBotsNotModified());
	case mtpc_messages_getStickers:
		return Serialize(MTP_messages_stickersNotModified());
	case mtpc_account_getDefaultEmojiStatuses:
		return Serialize(MTP_account_emojiStatusesNotModified());
	case mtpc_account_getContentSettings:
		return Serialize(MTP_account_contentSettings(
			MTP_flags(MTPDaccount_contentSettings::Flags(0))));
	case mtpc_help_getTermsOfServiceUpdate:
		return Serialize(MTP_help_termsOfServiceUpdateEmpty(
			MTP_int(base::unixtime::now() + 86400)));
	case mtpc_account_updateStatus:
		return Serialize(MTP_boolTrue());
	case mtpc_updates_getState:
		return Serialize(EmptyState());
	case mtpc_updates_getDifference:
		return Serialize(MTP_updates_differenceEmpty(
			MTP_int(base::unixtime::now()),
			MTP_int(1)));
	case mtpc_messages_getDialogFilters:
		return Serialize(MTP_messages_dialogFilters(
			MTP_flags(MTPDmessages_dialogFilters::Flags(0)),
			MTP_vector<MTPDialogFilter>()));
	case mtpc_messages_getDialogs:
		return Serialize(MTP_messages_dialogs(
			MTP_vector<MTPDialog>(),
			MTP_vector<MTPMessage>(),
			MTP_vector<MTPChat>(),
			MTP_vector<MTPUser>()));
	case mtpc_messages_getPinnedDialogs:
		return Serialize(MTP_messages_peerDialogs(
			MTP_vector<MTPDialog>(),
			MTP_vector<MTPMessage>(),
			MTP_vector<MTPChat>(),
			MTP_vector<MTPUser>(),
			EmptyState()));
	case mtpc_messages_getAvailableEffects:
		return Serialize(MTP_messages_availableEffectsNotModified());
	case mtpc_users_getUsers:
		return Serialize(MTP_vector<MTPUser>());
	case mtpc_contacts_getContacts:
		// Must be the real constructor, not contactsNotModified: only the
		// former sets Data::Session::contactsLoaded(), and until that is true
		// the chat list renders "Loading…" forever instead of its empty state.
		return Serialize(MTP_contacts_contacts(
			MTP_vector<MTPContact>(),
			MTP_int(0),
			MTP_vector<MTPUser>()));
	}
	return std::nullopt;
}

// One line per distinct method, not per call — the client retries, and a log
// that scrolls is a log nobody reads. Answered methods are traced too: knowing
// what the client *asked for* and got is what turns "the list says Loading…"
// into a specific missing reply.
void Trace(mtpTypeId method, bool answered) {
	static auto seen = base::flat_set<mtpTypeId>();
	if (seen.emplace(method).second) {
		LOG(("Reader: method 0x%1 %2."
			).arg(QString::number(method, 16)
			).arg(answered ? u"answered"_q : u"REFUSED (no local answer)"_q));
	}
}

} // namespace

void HandleRequest(
		not_null<MTP::Instance*> instance,
		mtpRequestId requestId,
		const SerializedRequest &request) {
	const auto method = MethodId(request);
	auto answer = AnswerFromPack(method, request);
	if (!answer) {
		answer = Answer(method);
	}
	Trace(method, answer.has_value());
	if (!answer) {
		answer = Serialize(MTP_rpc_error(
			MTP_int(400),
			MTP_string("READER_MODE_UNSUPPORTED")));
	}
	const auto reply = *answer;

	// Replies must not arrive inline: callers routinely finish setting
	// themselves up after send() returns, and the network never answers
	// that fast either.
	const auto guard = QPointer<MTP::Instance>(instance.get());
	InvokeQueued(instance, [=] {
		if (guard) {
			guard->processCallback({
				.reply = reply,
				.requestId = requestId,
			});
		}
	});
}

} // namespace Lelegam::Reader
