/*
Lelegam fork — Reader Mode: the loaded archive. See reader_pack.h.
*/
#include "lelegam/reader/reader_pack.h"

#include "lelegam/reader/reader_mode.h" // Lelegam::Reader::IsDeleted.
#include "lelegam/reader/reader_tl.h"
#include "ui/image/image_prepare.h" // Images::ExpandInlineBytes.

#include <QtCore/QDir>
#include <QtCore/QFile>
#include <QtCore/QJsonArray>
#include <QtCore/QJsonDocument>
#include <QtCore/QJsonObject>

namespace Lelegam::Reader {
namespace {

// Walks the length-prefixed records FrameRecord() wrote: [uint32 LE size][bytes].
void ForEachRecord(
		const QByteArray &bytes,
		Fn<void(const QByteArray&)> callback) {
	auto offset = 0;
	while (offset + int(sizeof(quint32)) <= bytes.size()) {
		auto size = quint32(0);
		for (auto i = 0; i != int(sizeof(size)); ++i) {
			size |= quint32(uchar(bytes[offset + i])) << (8 * i);
		}
		offset += int(sizeof(size));
		if (offset + int(size) > bytes.size()) {
			break;
		}
		callback(bytes.mid(offset, int(size)));
		offset += int(size);
	}
}

[[nodiscard]] QByteArray ReadWhole(const QString &path) {
	auto file = QFile(path);
	return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray();
}

[[nodiscard]] bool IsUserConstructor(mtpTypeId cons) {
	return (cons == mtpc_user) || (cons == mtpc_userEmpty);
}

[[nodiscard]] UserId UserIdOf(const MTPUser &user) {
	return user.match([](const MTPDuser &data) {
		return UserId(data.vid().v);
	}, [](const MTPDuserEmpty &data) {
		return UserId(data.vid().v);
	});
}

[[nodiscard]] bool IsSelf(const MTPUser &user) {
	return user.match([](const MTPDuser &data) {
		return data.is_self();
	}, [](const MTPDuserEmpty &) {
		return false;
	});
}

[[nodiscard]] int32 MessageId(const MTPMessage &message) {
	return message.match([](const auto &data) {
		return int32(data.vid().v);
	});
}

// The tiny blurred preview embedded in a peer's photo TL. Expanding it yields a
// low-resolution but real avatar without any download.
[[nodiscard]] QByteArray UserAvatar(const MTPUser &user) {
	return user.match([](const MTPDuser &data) -> QByteArray {
		const auto photo = data.vphoto();
		if (!photo) {
			return {};
		}
		return photo->match([](const MTPDuserProfilePhoto &data) -> QByteArray {
			const auto stripped = data.vstripped_thumb();
			return stripped
				? Images::ExpandInlineBytes(stripped->v)
				: QByteArray();
		}, [](const MTPDuserProfilePhotoEmpty &) -> QByteArray {
			return {};
		});
	}, [](const MTPDuserEmpty &) -> QByteArray {
		return {};
	});
}

[[nodiscard]] QByteArray ChatAvatar(const MTPChat &chat) {
	const auto fromPhoto = [](const MTPChatPhoto &photo) -> QByteArray {
		return photo.match([](const MTPDchatPhoto &data) -> QByteArray {
			const auto stripped = data.vstripped_thumb();
			return stripped
				? Images::ExpandInlineBytes(stripped->v)
				: QByteArray();
		}, [](const MTPDchatPhotoEmpty &) -> QByteArray {
			return {};
		});
	};
	return chat.match([&](const MTPDchat &data) {
		return fromPhoto(data.vphoto());
	}, [&](const MTPDchannel &data) {
		return fromPhoto(data.vphoto());
	}, [](const auto &) -> QByteArray {
		return {};
	});
}

} // namespace

const MTPUser *LoadedPack::selfUser() const {
	return (_selfIndex >= 0 && _selfIndex < int(_users.size()))
		? &_users[_selfIndex]
		: nullptr;
}

const PackDialog *LoadedPack::dialogFor(PeerId peerId) const {
	for (const auto &dialog : _dialogs) {
		if (dialog.peerId == peerId) {
			return &dialog;
		}
	}
	return nullptr;
}

bool LoadedPack::loadFromFolder(const QString &folder) {
	const auto base = folder.endsWith('/') ? folder : (folder + '/');
	return loadFromEntries([base](const QString &name) {
		return ReadWhole(base + name);
	});
}

bool LoadedPack::loadFromBlob(const QByteArray &blob) {
	auto entries = std::map<QString, QByteArray>();
	for (auto &entry : ParsePackBlob(blob)) {
		entries.emplace(std::move(entry.name), std::move(entry.data));
	}
	if (entries.empty()) {
		LOG(("Reader Pack: appended blob is empty or malformed."));
		return false;
	}
	return loadFromEntries([entries = std::move(entries)](
			const QString &name) {
		const auto i = entries.find(name);
		return (i != entries.end()) ? i->second : QByteArray();
	});
}

bool LoadedPack::loadFromEntries(Fn<QByteArray(const QString&)> read) {
	const auto manifestBytes = read(u"manifest.json"_q);
	if (manifestBytes.isEmpty()) {
		LOG(("Reader Pack: no manifest.json entry."));
		return false;
	}
	const auto doc = QJsonDocument::fromJson(manifestBytes);
	if (!doc.isObject()) {
		LOG(("Reader Pack: manifest.json is not an object."));
		return false;
	}
	const auto root = doc.object();
	if (root.value(u"format"_q).toString() != u"lelegam-reader-pack"_q) {
		LOG(("Reader Pack: unexpected format tag."));
		return false;
	}

	loadPeers(read(u"peers.tl"_q));
	loadChats(read, root.value(u"chats"_q).toArray());
	loadMedia(read, root.value(u"media"_q).toArray());

	const auto manifestSelf = PeerId(
		BareId(root.value(u"self_id"_q).toString().toULongLong()));
	resolveSelf(manifestSelf);

	_loaded = true;
	LOG(("Reader Pack: loaded %1 users, %2 chats, %3 dialogs, %4 media; self %5."
		).arg(_users.size()
		).arg(_chats.size()
		).arg(_dialogs.size()
		).arg(_media.size()
		).arg(_selfPeerId.value));
	return true;
}

void LoadedPack::loadPeers(const QByteArray &bytes) {
	ForEachRecord(bytes, [&](const QByteArray &record) {
		if (IsUserConstructor(PeekConstructor(record))) {
			auto ok = false;
			auto user = DeserializeTl<MTPUser>(record, &ok);
			if (ok) {
				if (auto avatar = UserAvatar(user); !avatar.isEmpty()) {
					_avatars.emplace(
						peerFromUser(UserIdOf(user)),
						std::move(avatar));
				}
				_users.push_back(std::move(user));
			}
		} else {
			auto ok = false;
			auto chat = DeserializeTl<MTPChat>(record, &ok);
			if (ok) {
				if (auto avatar = ChatAvatar(chat); !avatar.isEmpty()) {
					_avatars.emplace(chat.match([](const MTPDchat &data) {
						return peerFromChat(data.vid());
					}, [](const MTPDchannel &data) {
						return peerFromChannel(data.vid());
					}, [](const auto &) {
						return PeerId(0);
					}), std::move(avatar));
				}
				_chats.push_back(std::move(chat));
			}
		}
	});
}

void LoadedPack::loadChats(
		Fn<QByteArray(const QString&)> read,
		const QJsonArray &chats) {
	for (const auto &value : chats) {
		const auto object = value.toObject();
		const auto peerId = PeerId(
			BareId(object.value(u"peer_id"_q).toString().toULongLong()));
		if (!peerId) {
			continue;
		}
		// Key entries by peer id, matching how the exporter names them.
		const auto bytes = read(u"chats/"_q
			+ QString::number(peerId.value)
			+ u".tl"_q);

		auto dialog = PackDialog();
		dialog.peerId = peerId;
		ForEachRecord(bytes, [&](const QByteArray &record) {
			auto ok = false;
			auto message = DeserializeTl<MTPMessage>(record, &ok);
			if (!ok) {
				return;
			}
			const auto id = MessageId(message);
			// Messages the user deleted in the reader stay gone across reopens.
			if (IsDeleted(peerId.value, id)) {
				return;
			}
			dialog.topMessageId = std::max(dialog.topMessageId, id);
			dialog.messages.push_back(std::move(message));
		});
		_dialogs.push_back(std::move(dialog));
	}
}

void LoadedPack::loadMedia(
		Fn<QByteArray(const QString&)> read,
		const QJsonArray &media) {
	for (const auto &value : media) {
		const auto name = value.toString();
		if (name.isEmpty()) {
			continue;
		}
		auto bytes = read(name);
		if (!bytes.isEmpty()) {
			_media.emplace(name, std::move(bytes));
		}
	}
}

QByteArray LoadedPack::mediaBytes(
		uint64 id,
		const QByteArray &thumbSize) const {
	const auto exact = _media.find(
		Lelegam::Reader::MediaEntryName(id, thumbSize));
	if (exact != _media.end()) {
		return exact->second;
	}
	// No exact size: return the largest stored file for this id, so a request
	// for a size we did not keep still shows something.
	const auto prefix = Lelegam::Reader::MediaEntryPrefix(id);
	auto best = QByteArray();
	for (const auto &[name, bytes] : _media) {
		if (name.startsWith(prefix) && bytes.size() > best.size()) {
			best = bytes;
		}
	}
	return best;
}

QByteArray LoadedPack::avatarBytes(PeerId peerId) const {
	const auto i = _avatars.find(peerId);
	return (i != _avatars.end()) ? i->second : QByteArray();
}

void LoadedPack::resolveSelf(PeerId manifestSelfId) {
	// Trust the manifest's self_id when it points at a user we have; otherwise
	// fall back to the user carrying the is_self flag. Older packs wrote self_id
	// as 0, so the flag is the reliable signal.
	if (manifestSelfId) {
		for (auto i = 0; i != int(_users.size()); ++i) {
			if (peerFromUser(UserIdOf(_users[i])) == manifestSelfId) {
				_selfIndex = i;
				_selfPeerId = manifestSelfId;
				return;
			}
		}
	}
	for (auto i = 0; i != int(_users.size()); ++i) {
		if (IsSelf(_users[i])) {
			_selfIndex = i;
			_selfPeerId = peerFromUser(UserIdOf(_users[i]));
			return;
		}
	}
	LOG(("Reader Pack: no self user found in the archive."));
}

LoadedPack &CurrentPack() {
	static auto result = LoadedPack();
	return result;
}

bool LoadPack(const QString &folder) {
	return CurrentPack().loadFromFolder(folder);
}

bool LoadPackBlob(const QByteArray &blob) {
	return CurrentPack().loadFromBlob(blob);
}

} // namespace Lelegam::Reader
