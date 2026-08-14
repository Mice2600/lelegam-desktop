/*
Lelegam fork — Reader Mode: the loaded archive. See reader_mode.h.

Holds the raw TL an export wrote (peers.tl, chats/<peerId>.tl, manifest.json),
parsed back into MTP objects. The responder answers the client's requests out of
this, so the reader renders the archive through the ordinary Telegram UI.

P2 loads from an inspectable folder (the `lelegam_reader` directory an export
produces). Folding the pack into the executable is P3.
*/
#pragma once

#include "data/data_peer_id.h"

#include <QtCore/QJsonArray>

namespace Lelegam::Reader {

struct PackDialog {
	PeerId peerId = 0;
	int32 topMessageId = 0;
	// Oldest-first, as the export wrote them.
	std::vector<MTPMessage> messages;
};

class LoadedPack {
public:
	// Loads an exported `lelegam_reader` folder (P2 dev path).
	[[nodiscard]] bool loadFromFolder(const QString &folder);
	// Loads a pack appended to the executable (P3).
	[[nodiscard]] bool loadFromBlob(const QByteArray &blob);
	[[nodiscard]] bool loaded() const {
		return _loaded;
	}

	[[nodiscard]] PeerId selfPeerId() const {
		return _selfPeerId;
	}
	// The archived account's own user, for opening the session. Null if the
	// pack somehow carries no self user.
	[[nodiscard]] const MTPUser *selfUser() const;

	[[nodiscard]] const std::vector<MTPUser> &users() const {
		return _users;
	}
	[[nodiscard]] const std::vector<MTPChat> &chats() const {
		return _chats;
	}
	[[nodiscard]] const std::vector<PackDialog> &dialogs() const {
		return _dialogs;
	}
	[[nodiscard]] const PackDialog *dialogFor(PeerId peerId) const;

	// Bytes for a media file the client asked for. Prefers an exact size match,
	// then any stored size for the same id (so a request for a size we did not
	// keep still shows the one we did). Empty if the archive has no such file.
	[[nodiscard]] QByteArray mediaBytes(
		uint64 id,
		const QByteArray &thumbSize) const;

	// The peer's avatar, expanded from the stripped thumbnail embedded in its
	// TL. Low-resolution but real; empty if the peer has no photo.
	[[nodiscard]] QByteArray avatarBytes(PeerId peerId) const;

private:
	// Both folder and blob loading funnel here: `read(name)` yields the bytes of
	// a named entry ("manifest.json", "peers.tl", "chats/<id>.tl").
	[[nodiscard]] bool loadFromEntries(Fn<QByteArray(const QString&)> read);
	void loadPeers(const QByteArray &bytes);
	void loadChats(
		Fn<QByteArray(const QString&)> read,
		const QJsonArray &chats);
	void loadMedia(
		Fn<QByteArray(const QString&)> read,
		const QJsonArray &media);
	void resolveSelf(PeerId manifestSelfId);

	bool _loaded = false;
	std::vector<MTPUser> _users;
	std::vector<MTPChat> _chats;
	std::vector<PackDialog> _dialogs;
	std::map<QString, QByteArray> _media; // entry name -> bytes
	std::map<PeerId, QByteArray> _avatars; // expanded stripped-thumb JPEG
	int _selfIndex = -1; // into _users
	PeerId _selfPeerId = 0;

};

// The archive the running reader is showing. Empty until a load succeeds.
[[nodiscard]] LoadedPack &CurrentPack();
[[nodiscard]] bool LoadPack(const QString &folder);
[[nodiscard]] bool LoadPackBlob(const QByteArray &blob);

} // namespace Lelegam::Reader
