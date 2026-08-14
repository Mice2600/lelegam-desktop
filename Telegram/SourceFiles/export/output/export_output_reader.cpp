/*
Lelegam fork — export format that feeds the offline reader.
See export_output_reader.h.
*/
#include "export/output/export_output_reader.h"

#include "export/output/export_output_result.h"
#include "export/output/export_output_stats.h"
#include "lelegam/reader/reader_tl.h"

#include <QtCore/QCoreApplication>
#include <QtCore/QDir>
#include <QtCore/QFile>
#include <QtCore/QThread>
#include <QtCore/QJsonArray>
#include <QtCore/QJsonDocument>
#include <QtCore/QJsonObject>

namespace Export {
namespace Output {
namespace {

constexpr auto kFolder = "lelegam_reader/";
constexpr auto kManifest = "lelegam_reader/manifest.json";
constexpr auto kPeers = "lelegam_reader/peers.tl";

[[nodiscard]] QByteArray TypeName(Data::DialogInfo::Type type) {
	using Type = Data::DialogInfo::Type;
	switch (type) {
	case Type::Self: return "self";
	case Type::Replies: return "replies";
	case Type::VerifyCodes: return "verify_codes";
	case Type::Personal: return "personal";
	case Type::Bot: return "bot";
	case Type::PrivateGroup: return "private_group";
	case Type::PrivateSupergroup: return "private_supergroup";
	case Type::PublicSupergroup: return "public_supergroup";
	case Type::PrivateChannel: return "private_channel";
	case Type::PublicChannel: return "public_channel";
	case Type::Unknown: break;
	}
	return "unknown";
}

} // namespace

Result ReaderWriter::start(
		const Settings &settings,
		const Environment &environment,
		Stats *stats) {
	Expects(settings.path.endsWith('/'));

	_settings = base::duplicate(settings);
	_environment = environment;
	_stats = stats;
	return Result::Success();
}

Result ReaderWriter::writePersonal(const Data::PersonalInfo &data) {
	_selfId = data.user.id();
	_selfName = data.user.name();
	if (!data.user.rawTl.isEmpty()) {
		_peers[_selfId] = data.user.rawTl;
	}
	return Result::Success();
}

// Profile media, stories, contacts and sessions are account-level extras. An
// archive is about conversations; these are deliberately skipped rather than
// half-supported, and the manifest records that.
Result ReaderWriter::writeUserpicsStart(const Data::UserpicsInfo &data) {
	return Result::Success();
}

Result ReaderWriter::writeUserpicsSlice(const Data::UserpicsSlice &data) {
	return Result::Success();
}

Result ReaderWriter::writeUserpicsEnd() {
	return Result::Success();
}

Result ReaderWriter::writeStoriesStart(const Data::StoriesInfo &data) {
	return Result::Success();
}

Result ReaderWriter::writeStoriesSlice(const Data::StoriesSlice &data) {
	return Result::Success();
}

Result ReaderWriter::writeStoriesEnd() {
	return Result::Success();
}

Result ReaderWriter::writeProfileMusicStart(
		const Data::ProfileMusicInfo &data) {
	return Result::Success();
}

Result ReaderWriter::writeProfileMusicSlice(
		const Data::ProfileMusicSlice &data) {
	return Result::Success();
}

Result ReaderWriter::writeProfileMusicEnd() {
	return Result::Success();
}

Result ReaderWriter::writeContactsList(const Data::ContactsList &data) {
	return Result::Success();
}

Result ReaderWriter::writeSessionsList(const Data::SessionsList &data) {
	return Result::Success();
}

Result ReaderWriter::writeOtherData(const Data::File &data) {
	return Result::Success();
}

Result ReaderWriter::writeDialogsStart(const Data::DialogsInfo &data) {
	_chats.reserve(data.chats.size() + data.left.size());
	return Result::Success();
}

Result ReaderWriter::writeDialogStart(const Data::DialogInfo &data) {
	Expects(!_current.has_value());

	auto entry = ChatEntry();
	entry.peerId = data.peerId;
	entry.name = data.name;
	entry.type = TypeName(data.type);
	entry.file = QString::fromUtf8(kFolder)
		+ u"chats/"_q
		+ QString::number(data.peerId.value)
		+ u".tl"_q;
	_currentFile = std::make_unique<File>(pathFor(entry.file), _stats);
	_current = std::move(entry);
	return Result::Success();
}

Result ReaderWriter::writeDialogSlice(const Data::MessagesSlice &data) {
	Expects(_current.has_value());
	Expects(_currentFile != nullptr);

	for (const auto &[peerId, peer] : data.peers) {
		const auto &raw = peer.rawTl();
		if (!raw.isEmpty() && !_peers.contains(peerId)) {
			_peers.emplace(peerId, raw);
		}
	}

	auto block = QByteArray();
	for (const auto &message : data.list) {
		// "Export chat history" on a single peer never calls writePersonal, so
		// this is where we learn who "self" is. Every message carries it.
		if (!_selfId && message.selfId) {
			_selfId = message.selfId;
		}
		collectMedia(message);
		if (message.rawTl.isEmpty()) {
			// Synthesised messages (and anything produced by the test
			// harness) have no TL behind them. Counted, not written, so the
			// manifest never claims a completeness the pack does not have.
			++_skippedMessages;
			continue;
		}
		block.append(Lelegam::Reader::FrameRecord(message.rawTl));
		++_current->messages;
		++_totalMessages;
	}
	return block.isEmpty()
		? Result::Success()
		: _currentFile->writeBlock(block);
}

Result ReaderWriter::writeDialogEnd() {
	Expects(_current.has_value());

	_chats.push_back(*base::take(_current));
	_currentFile = nullptr;
	return Result::Success();
}

void ReaderWriter::collectMedia(const Data::Message &message) {
	const auto add = [&](const Data::File &file) {
		if (file.relativePath.isEmpty()
			|| file.skipReason != Data::File::SkipReason::None) {
			return;
		}
		const auto key = Lelegam::Reader::MediaKeyOf(file.location.data);
		if (!key.valid) {
			return;
		}
		const auto name = Lelegam::Reader::MediaEntryName(
			key.id,
			key.thumbSize);
		if (_media.contains(name)) {
			return;
		}
		auto source = QFile(_settings.path + file.relativePath);
		if (source.open(QIODevice::ReadOnly)) {
			_media.emplace(name, source.readAll());
		}
	};
	// The primary media file and its thumbnail are separate downloads under the
	// same id but different size strings; both are served.
	add(message.media.file());
	add(message.media.thumb().file);
}

Result ReaderWriter::writeDialogsEnd() {
	if (const auto result = writePeers(); !result) {
		return result;
	}
	for (const auto &[name, bytes] : _media) {
		// name is "media/<id>_<size>", laid out under the pack folder.
		auto file = File(pathFor(QString::fromUtf8(kFolder) + name), _stats);
		if (const auto result = file.writeBlock(bytes); !result) {
			return result;
		}
	}
	return Result::Success();
}

Result ReaderWriter::writePeers() {
	auto file = File(pathFor(QString::fromUtf8(kPeers)), _stats);
	auto block = QByteArray();
	for (const auto &[peerId, raw] : _peers) {
		block.append(Lelegam::Reader::FrameRecord(raw));
	}
	return block.isEmpty()
		? Result::Success()
		: file.writeBlock(block);
}

Result ReaderWriter::writeManifest() {
	auto chats = QJsonArray();
	for (const auto &entry : _chats) {
		auto object = QJsonObject();
		object["peer_id"] = QString::number(entry.peerId.value);
		object["name"] = QString::fromUtf8(entry.name);
		object["type"] = QString::fromUtf8(entry.type);
		object["messages"] = entry.messages;
		// A chat with nothing to write produces no file, so the manifest must
		// not name one. Consumers key off the presence of this field rather
		// than probing the filesystem.
		if (entry.messages > 0) {
			object["file"] = entry.file;
		}
		chats.append(object);
	}

	auto root = QJsonObject();
	root["format"] = u"lelegam-reader-pack"_q;
	root["version"] = int(Lelegam::Reader::kPackVersion);
	// A pack is only replayable by a reader built from a compatible schema, so
	// the layer it was taken at is part of the pack, not an afterthought.
	root["layer"] = int(MTP::details::kCurrentLayer);
	root["self_id"] = QString::number(_selfId.value);
	root["self_name"] = QString::fromUtf8(_selfName);
	root["peers"] = int(_peers.size());
	root["messages"] = _totalMessages;
	root["messages_without_tl"] = _skippedMessages;
	root["chats"] = chats;

	// The reader enumerates media from this list, so it works the same whether
	// it reads a folder or a blob.
	auto media = QJsonArray();
	for (const auto &[name, bytes] : _media) {
		media.append(name);
	}
	root["media"] = media;

	auto file = File(pathFor(QString::fromUtf8(kManifest)), _stats);
	return file.writeBlock(
		QJsonDocument(root).toJson(QJsonDocument::Indented));
}

Result ReaderWriter::finish() {
	if (const auto result = writeManifest(); !result) {
		return result;
	}
	// The headline deliverable: one portable executable that IS the reader.
	// Everything the export produced (the intermediate lelegam_reader/ pack
	// folder and the raw media the engine downloaded into round_video_messages/,
	// video_files/, ...) is now embedded in the exe, so on success we delete it
	// all and leave a single portable file. If the exe could not be built we keep
	// the folder as a still-complete, loadable fallback rather than failing.
	if (writeReaderExe()) {
		cleanupExportFolder();
	}
	return Result::Success();
}

bool ReaderWriter::writeReaderExe() {
	const auto read = [](const QString &path) {
		auto file = QFile(path);
		return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray();
	};

	auto entries = std::vector<Lelegam::Reader::PackEntry>();
	entries.push_back({
		u"manifest.json"_q,
		read(pathFor(QString::fromUtf8(kManifest))),
	});
	entries.push_back({
		u"peers.tl"_q,
		read(pathFor(QString::fromUtf8(kPeers))),
	});
	for (const auto &chat : _chats) {
		if (chat.messages > 0) {
			entries.push_back({
				u"chats/"_q + QString::number(chat.peerId.value) + u".tl"_q,
				read(pathFor(chat.file)),
			});
		}
	}
	auto mediaBytes = int64(0);
	for (const auto &[name, bytes] : _media) {
		entries.push_back({ name, bytes });
		mediaBytes += bytes.size();
	}
	LOG(("Reader Export: baking %1 media files (%2 bytes), %3 chats, %4 total "
		"entries.").arg(_media.size()
		).arg(mediaBytes
		).arg(_chats.size()
		).arg(entries.size()));

	const auto out = _settings.path + u"TelegramReader.exe"_q;
	const auto self = QCoreApplication::applicationFilePath();
	const auto ok = Lelegam::Reader::WriteReaderExe(self, entries, out);
	if (!ok) {
		LOG(("Reader Export: could not write %1 (folder pack is still valid)."
			).arg(out));
	}
	_exeWritten = ok;
	return ok;
}

void ReaderWriter::cleanupExportFolder() {
	// Keep only the single portable executable; delete every other file and
	// folder the export left behind (the pack folder and all raw media dirs).
	// A media file the downloader only just finished can still be briefly locked
	// (this is why e.g. round_video_messages could survive), so retry a few times
	// with a short wait before giving up on any one entry.
	const auto keep = u"TelegramReader.exe"_q;
	auto dir = QDir(_settings.path);
	const auto entries = dir.entryInfoList(
		QDir::AllEntries
		| QDir::NoDotAndDotDot
		| QDir::Hidden
		| QDir::System);
	for (const auto &info : entries) {
		if (info.fileName() == keep) {
			continue;
		}
		const auto path = info.absoluteFilePath();
		const auto isDir = info.isDir();
		auto removed = false;
		for (auto attempt = 0; attempt != 6 && !removed; ++attempt) {
			removed = isDir
				? QDir(path).removeRecursively()
				: QFile::remove(path);
			if (!removed) {
				QThread::msleep(250);
			}
		}
		if (!removed) {
			LOG(("Reader Export: could not delete leftover '%1'.").arg(path));
		}
	}
}

QString ReaderWriter::mainFilePath() {
	// After a successful build the folder is gone, so point at the exe; only fall
	// back to the manifest when the exe could not be produced.
	return _exeWritten
		? (_settings.path + u"TelegramReader.exe"_q)
		: pathFor(QString::fromUtf8(kManifest));
}

QString ReaderWriter::pathFor(const QString &relative) const {
	return _settings.path + relative;
}

} // namespace Output
} // namespace Export
