/*
Lelegam fork — Reader Mode (desktop). See reader_mode.h.
*/
#include "lelegam/reader/reader_mode.h"

#include "base/flat_map.h"
#include "base/flat_set.h"
#include "core/application.h" // Core::Quit for -makereader.
#include "export/export_settings.h"
#include "export/output/export_output_abstract.h"
#include "export/output/export_output_stats.h"
#include "lelegam/reader/reader_pack.h"
#include "main/main_account.h"
#include "main/main_domain.h"
#include "main/main_session_settings.h" // createSession's defaulted argument.

#include <QtCore/QCryptographicHash>
#include <QtCore/QDir>
#include <QtCore/QJsonArray>
#include <QtCore/QJsonDocument>
#include <QtCore/QJsonObject>
#include <QtCore/QStandardPaths>

namespace Lelegam::Reader {
namespace {

struct State {
	bool active = false;
	bool exportSelfTest = false;
	PackInfo pack;
	QString packFolder;
	QString makeReaderFolder;
	QString saveTestPath;
	QString workingDir;
	QString exePath;

	bool deletedLoaded = false;
	base::flat_set<QString> deleted; // "peerRaw:messageId"
};

State &Current() {
	static auto result = State();
	return result;
}

// Reads the trailer from the end of `path`, if there is a valid one. A plain
// Lelegam client has none, so this is also how the binary tells the two modes
// apart.
[[nodiscard]] std::optional<PackInfo> ReadFooter(const QString &path) {
	auto file = QFile(path);
	if (!file.open(QIODevice::ReadOnly)) {
		return std::nullopt;
	}
	const auto total = file.size();
	if (total <= kFooterSize) {
		return std::nullopt;
	} else if (!file.seek(total - kFooterSize)) {
		return std::nullopt;
	}
	const auto footer = file.read(kFooterSize);
	if (footer.size() != kFooterSize) {
		return std::nullopt;
	} else if (!footer.startsWith(QByteArray::fromRawData(
		kFooterMagic,
		kFooterMagicSize))) {
		return std::nullopt;
	}

	const auto fields = footer.mid(kFooterMagicSize);
	auto stream = QDataStream(fields);
	stream.setByteOrder(QDataStream::LittleEndian);
	auto pack = PackInfo();
	auto checksum = quint32();
	auto offset = qint64();
	auto size = qint64();
	auto version = quint32();
	stream >> offset >> size >> version >> checksum;
	if (stream.status() != QDataStream::Ok) {
		return std::nullopt;
	}
	pack.offset = offset;
	pack.size = size;
	pack.version = version;

	if (checksum != FooterChecksum(pack)) {
		LOG(("Reader Error: footer checksum mismatch, ignoring the pack."));
		return std::nullopt;
	} else if (pack.offset <= 0
		|| pack.size <= 0
		|| pack.offset + pack.size + kFooterSize != total) {
		LOG(("Reader Error: footer does not describe this file, ignoring."));
		return std::nullopt;
	}
	return pack;
}

[[nodiscard]] bool CanWriteInto(const QString &dir) {
	if (!QDir().mkpath(dir)) {
		return false;
	}
	auto probe = QFile(dir + u"/.lelegam-probe"_q);
	if (!probe.open(QIODevice::WriteOnly)) {
		return false;
	}
	probe.close();
	probe.remove();
	return true;
}

// Reader mode must never share the user's tdata: it would rewrite their
// settings and, worse, could be mistaken for their real account. It also must
// never scatter its own throwaway state (tdata, logs, delete records) beside the
// archive exe — the deliverable is a single portable file, so running it must
// not litter its folder. Keep everything in temp, in a folder keyed by a STABLE
// hash of the exe's location so distinct archives (even identically named) get
// their own state and copying the exe elsewhere starts clean.
[[nodiscard]] QString ComputeWorkingDir(const QString &exePath) {
	const auto info = QFileInfo(exePath);
	const auto name = info.completeBaseName();
	const auto key = QString::fromLatin1(QCryptographicHash::hash(
		info.absoluteFilePath().toUtf8(),
		QCryptographicHash::Md5).toHex().left(12));
	const auto temp = QStandardPaths::writableLocation(
		QStandardPaths::TempLocation);
	const auto base = (temp.isEmpty() ? QDir::tempPath() : temp)
		+ u"/LelegamReader/"_q + name + '_' + key + '/';
	if (CanWriteInto(base)) {
		return base;
	}
	// Last resort: beside the exe (keeps the reader working even if temp is
	// somehow unwritable), which is the old behaviour.
	return info.absolutePath() + '/' + name + u"_data/"_q;
}

// P0 placeholder: a self user good enough to open a session with. It becomes
// the exported account's real MTPUser once the pack carries one.
[[nodiscard]] MTPUser SelfUser() {
	using Flag = MTPDuser::Flag;
	return MTP_user(
		MTP_flags(Flag::f_self | Flag::f_first_name),
		MTP_long(777000),
		MTPlong(), // access_hash
		MTP_string("Archive"),
		MTPstring(), // last_name
		MTPstring(), // username
		MTPstring(), // phone
		MTPUserProfilePhoto(),
		MTPUserStatus(),
		MTPint(), // bot_info_version
		MTPVector<MTPRestrictionReason>(),
		MTPstring(), // bot_inline_placeholder
		MTPstring(), // lang_code
		MTPEmojiStatus(),
		MTPVector<MTPUsername>(),
		MTPRecentStory(),
		MTPPeerColor(), // color
		MTPPeerColor(), // profile_color
		MTPint(), // bot_active_users
		MTPlong(), // bot_verification_icon
		MTPlong()); // send_paid_messages_stars
}

[[nodiscard]] QByteArray ReadFile(const QString &path) {
	auto file = QFile(path);
	return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray();
}

[[nodiscard]] QString DeletedKey(uint64 peerRaw, int64 messageId) {
	return QString::number(peerRaw) + ':' + QString::number(messageId);
}

[[nodiscard]] QString DeletedFilePath() {
	const auto &dir = Current().workingDir;
	return dir.isEmpty() ? QString() : (dir + u"reader_deleted.txt"_q);
}

void EnsureDeletedLoaded() {
	auto &state = Current();
	if (state.deletedLoaded) {
		return;
	}
	state.deletedLoaded = true;
	const auto path = DeletedFilePath();
	if (path.isEmpty()) {
		return;
	}
	const auto bytes = ReadFile(path);
	for (const auto &line : bytes.split('\n')) {
		const auto key = QString::fromUtf8(line).trimmed();
		if (!key.isEmpty()) {
			state.deleted.emplace(key);
		}
	}
}

// Reads the pack blob appended to our own executable, as located by the footer.
[[nodiscard]] QByteArray ReadAppendedPack() {
	const auto &state = Current();
	auto file = QFile(state.exePath);
	if (!file.open(QIODevice::ReadOnly) || !file.seek(state.pack.offset)) {
		return QByteArray();
	}
	return file.read(state.pack.size);
}

} // namespace

void Detect(const QString &exePath, const QStringList &arguments) {
	auto &state = Current();
	state.exePath = exePath;

	state.exportSelfTest = arguments.contains(
		QString::fromUtf8(kExportSelfTestArgument));

	const auto valueAfter = [&](const char *flag) {
		const auto index = arguments.indexOf(QString::fromUtf8(flag));
		return (index >= 0 && index + 1 < arguments.size())
			? arguments[index + 1]
			: QString();
	};
	state.packFolder = valueAfter(kPackArgument);
	state.makeReaderFolder = valueAfter(kMakeReaderArgument);
	state.saveTestPath = valueAfter(kSaveTestArgument);

	const auto forced = arguments.contains(QString::fromUtf8(kForceArgument))
		|| !state.packFolder.isEmpty()
		|| !state.makeReaderFolder.isEmpty();
	if (const auto pack = ReadFooter(exePath)) {
		state.pack = *pack;
		state.active = true;
	} else if (forced) {
		state.active = true;
	}
	if (state.active) {
		state.workingDir = ComputeWorkingDir(exePath);
	}
}

bool Active() {
	return Current().active;
}

PackInfo Pack() {
	return Current().pack;
}

QString WorkingDir() {
	return Current().workingDir;
}

void StartSession(not_null<Main::Domain*> domain) {
	// -makereader builds an exe and quits (see RunMakeReader); it must not open
	// a session.
	if (!Active() || !Current().makeReaderFolder.isEmpty()) {
		return;
	}
	const auto &pack = Pack();
	LOG(("Reader: starting offline session, pack %1 bytes at offset %2."
		).arg(pack.size
		).arg(pack.offset));

	const auto account = &domain->active();
	if (account->sessionExists()) {
		LOG(("Reader Error: a session already exists, not opening archive."));
		return;
	}

	// Load the archive and open the session as its real account, so the whole
	// UI believes it is that user. Falls back to a placeholder self if there is
	// no pack yet (bare -readermode) or it carries no self user.
	const auto loaded = [&] {
		const auto &folder = Current().packFolder;
		if (!folder.isEmpty()) {
			return LoadPack(folder); // P2 dev path: an exported folder.
		} else if (!pack.empty()) {
			return LoadPackBlob(ReadAppendedPack()); // P3: pack in the exe.
		}
		return false;
	}();
	const auto self = [&]() -> MTPUser {
		if (loaded) {
			if (const auto packSelf = CurrentPack().selfUser()) {
				return *packSelf;
			}
			LOG(("Reader: pack has no self user, using a placeholder."));
		}
		return SelfUser();
	}();
	account->createSession(self);
}

void RunExportSelfTest() {
	if (!Current().exportSelfTest) {
		return;
	}
	const auto folder = Current().workingDir.isEmpty()
		? (QDir::currentPath() + '/')
		: Current().workingDir;

	auto environment = Export::Environment();
	environment.internalLinksDomain = u"https://t.me/"_q;
	environment.aboutTelegram = "Lelegam reader export self test.";

	const auto writer = Export::Output::CreateWriter(
		Export::Output::Format::Reader);

	// produceTestExample asserts on any failed write, so reaching the log line
	// below means every callback in the writer ran and produced a file.
	const auto stats = writer->produceTestExample(folder, environment);
	LOG(("Reader: export self test wrote %1 (%2 files)."
		).arg(writer->mainFilePath()
		).arg(stats.filesCount()));
}

void RecordDeleted(uint64 peerRaw, int64 messageId) {
	if (!Active()) {
		return;
	}
	EnsureDeletedLoaded();
	const auto key = DeletedKey(peerRaw, messageId);
	if (!Current().deleted.emplace(key).second) {
		return; // already recorded
	}
	const auto path = DeletedFilePath();
	if (path.isEmpty()) {
		return;
	}
	auto file = QFile(path);
	if (file.open(QIODevice::Append)) {
		file.write(key.toUtf8());
		file.write("\n");
	}
}

bool IsDeleted(uint64 peerRaw, int64 messageId) {
	if (!Active()) {
		return false;
	}
	EnsureDeletedLoaded();
	return Current().deleted.contains(DeletedKey(peerRaw, messageId));
}

namespace {

// The photo/document ids a message points at. Pack media is named
// "media/<id>_<size>", so these ids are what decides which media entries a
// message keeps alive. Only photo and document are handled (the id-bearing media
// that fills an archive); anything else simply never contributes an id, which is
// safe for the subtractive prune below.
void CollectMediaIds(const MTPMessage &message, base::flat_set<uint64> &into) {
	message.match([&](const MTPDmessage &data) {
		const auto media = data.vmedia();
		if (!media) {
			return;
		}
		media->match([&](const MTPDmessageMediaPhoto &m) {
			if (const auto photo = m.vphoto()) {
				photo->match([&](const MTPDphoto &p) {
					into.emplace(uint64(p.vid().v));
				}, [](const MTPDphotoEmpty &) {});
			}
		}, [&](const MTPDmessageMediaDocument &m) {
			if (const auto document = m.vdocument()) {
				document->match([&](const MTPDdocument &d) {
					into.emplace(uint64(d.vid().v));
				}, [](const MTPDdocumentEmpty &) {});
			}
		}, [](const auto &) {});
	}, [](const auto &) {});
}

// "media/<id>_<size>" -> <id>, or 0 if the name is not a media entry.
[[nodiscard]] uint64 MediaEntryId(const QString &name) {
	const auto prefix = u"media/"_q;
	if (!name.startsWith(prefix)) {
		return 0;
	}
	const auto rest = name.mid(prefix.size());
	const auto underscore = rest.indexOf('_');
	return (underscore > 0 ? rest.left(underscore) : rest).toULongLong();
}

// Walks the length-prefixed MTPMessage records of one chats/<peer>.tl entry,
// drops those recorded as deleted for `peerRaw`, and returns the re-framed
// survivors. `kept` receives the surviving message count; the media ids of kept
// vs dropped messages are gathered so their media can be pruned later.
[[nodiscard]] QByteArray FilterChatEntry(
		const QByteArray &data,
		uint64 peerRaw,
		int &kept,
		base::flat_set<uint64> &survivingMediaIds,
		base::flat_set<uint64> &deletedMediaIds) {
	auto result = QByteArray();
	kept = 0;
	const auto size = data.size();
	auto offset = 0;
	while (offset + 4 <= size) {
		const auto recordLen = int(ReadLE(data, offset, 4));
		offset += 4;
		if (recordLen < 0 || offset + recordLen > size) {
			break;
		}
		const auto record = data.mid(offset, recordLen);
		offset += recordLen;
		auto ok = false;
		const auto message = DeserializeTl<MTPMessage>(record, &ok);
		if (ok) {
			auto id = int64(0);
			message.match([&](const auto &fields) {
				id = int64(fields.vid().v);
			});
			if (IsDeleted(peerRaw, id)) {
				CollectMediaIds(message, deletedMediaIds);
				continue; // drop this message from the new archive
			}
			CollectMediaIds(message, survivingMediaIds);
		}
		result.append(FrameRecord(record));
		++kept;
	}
	return result;
}

// Rewrites manifest.json to match the pack after deletions: per-chat and total
// message counts (dropping the "file" field for any chat left empty), and the
// "media" list with pruned entries removed.
[[nodiscard]] QByteArray RewriteManifest(
		const QByteArray &json,
		const base::flat_map<uint64, int> &counts,
		const base::flat_set<QString> &prunedMediaNames) {
	auto doc = QJsonDocument::fromJson(json);
	if (!doc.isObject()) {
		return json;
	}
	auto root = doc.object();
	auto chats = root.value(u"chats"_q).toArray();
	auto total = 0;
	for (auto i = 0; i != chats.size(); ++i) {
		auto object = chats[i].toObject();
		const auto peerRaw = object.value(u"peer_id"_q).toString().toULongLong();
		const auto it = counts.find(peerRaw);
		const auto kept = (it != counts.end())
			? it->second
			: object.value(u"messages"_q).toInt();
		object[u"messages"_q] = kept;
		if (kept <= 0) {
			object.remove(u"file"_q);
		}
		total += kept;
		chats[i] = object;
	}
	root[u"chats"_q] = chats;
	root[u"messages"_q] = total;
	if (!prunedMediaNames.empty()) {
		const auto media = root.value(u"media"_q).toArray();
		auto stillHere = QJsonArray();
		for (const auto &value : media) {
			if (!prunedMediaNames.contains(value.toString())) {
				stillHere.append(value);
			}
		}
		root[u"media"_q] = stillHere;
	}
	doc.setObject(root);
	return doc.toJson(QJsonDocument::Indented);
}

} // namespace

bool HasPendingChanges() {
	if (!Active()) {
		return false;
	}
	EnsureDeletedLoaded();
	return !Current().deleted.empty();
}

QString DefaultSavePath() {
	const auto &state = Current();
	if (!state.active || state.exePath.isEmpty()) {
		return QString();
	}
	const auto info = QFileInfo(state.exePath);
	return info.absolutePath()
		+ '/'
		+ info.completeBaseName()
		+ u" (updated).exe"_q;
}

bool SaveModifiedArchive(const QString &outPath) {
	const auto &state = Current();
	if (!state.active
		|| state.exePath.isEmpty()
		|| state.pack.empty()
		|| outPath.isEmpty()) {
		return false;
	}
	EnsureDeletedLoaded();

	// Read our own base program bytes and the appended pack blob. The base is
	// everything before the pack (offset), i.e. the original program, so building
	// on top of it does not bloat the file with the old, unfiltered pack.
	auto exe = QFile(state.exePath);
	if (!exe.open(QIODevice::ReadOnly)) {
		return false;
	}
	const auto baseBytes = exe.read(state.pack.offset);
	if (int64(baseBytes.size()) != state.pack.offset
		|| !exe.seek(state.pack.offset)) {
		return false;
	}
	const auto blob = exe.read(state.pack.size);
	exe.close();
	if (int64(blob.size()) != state.pack.size) {
		return false;
	}

	auto entries = ParsePackBlob(blob);
	if (entries.empty()) {
		return false;
	}

	// Drop deleted messages from every chat entry, remembering the new counts and
	// which media ids the kept vs dropped messages reference.
	auto counts = base::flat_map<uint64, int>();
	auto survivingMediaIds = base::flat_set<uint64>();
	auto deletedMediaIds = base::flat_set<uint64>();
	const auto chatsPrefix = u"chats/"_q;
	for (auto &entry : entries) {
		if (!entry.name.startsWith(chatsPrefix)) {
			continue;
		}
		const auto rest = entry.name.mid(chatsPrefix.size());
		const auto dot = rest.indexOf('.');
		const auto peerRaw = (dot > 0 ? rest.left(dot) : rest).toULongLong();
		auto kept = 0;
		entry.data = FilterChatEntry(
			entry.data,
			peerRaw,
			kept,
			survivingMediaIds,
			deletedMediaIds);
		counts.emplace(peerRaw, kept);
	}

	// Prune media referenced ONLY by deleted messages (never by a survivor), so
	// the new archive actually shrinks. This is subtractive on purpose: a media
	// id has to be seen on a deleted message to be a candidate, so media we could
	// not attribute is always kept — we never drop something still on screen.
	auto keptEntries = std::vector<PackEntry>();
	auto prunedMediaNames = base::flat_set<QString>();
	keptEntries.reserve(entries.size());
	for (auto &entry : entries) {
		const auto id = MediaEntryId(entry.name);
		if (id
			&& deletedMediaIds.contains(id)
			&& !survivingMediaIds.contains(id)) {
			prunedMediaNames.emplace(entry.name);
			continue; // drop this media entry
		}
		keptEntries.push_back(std::move(entry));
	}
	entries = std::move(keptEntries);

	// Bring the manifest in line with the filtered pack (counts + media list).
	for (auto &entry : entries) {
		if (entry.name == u"manifest.json"_q) {
			entry.data = RewriteManifest(entry.data, counts, prunedMediaNames);
			break;
		}
	}

	// base program + freshly built blob + footer = a clean single-file archive.
	const auto newBlob = BuildPackBlob(entries);
	if (QFile::exists(outPath) && !QFile::remove(outPath)) {
		return false;
	}
	auto out = QFile(outPath);
	if (!out.open(QIODevice::WriteOnly)) {
		return false;
	}
	if (out.write(baseBytes) != baseBytes.size()
		|| out.write(newBlob) != newBlob.size()) {
		return false;
	}
	auto pack = PackInfo();
	pack.offset = baseBytes.size();
	pack.size = newBlob.size();
	pack.version = kPackVersion;
	const auto footer = BuildFooter(pack);
	if (out.write(footer) != footer.size()) {
		return false;
	}
	out.close();
	return true;
}

void RunMakeReader() {
	const auto &folder = Current().makeReaderFolder;
	if (folder.isEmpty()) {
		return;
	}
	const auto base = folder.endsWith('/') ? folder : (folder + '/');

	// Same bundle the reader loads: manifest, peers, and one file per chat.
	auto entries = std::vector<PackEntry>();
	const auto manifest = ReadFile(base + u"manifest.json"_q);
	if (manifest.isEmpty()) {
		LOG(("Reader: -makereader found no manifest.json in %1.").arg(base));
		Core::Quit();
		return;
	}
	entries.push_back({ u"manifest.json"_q, manifest });
	entries.push_back({ u"peers.tl"_q, ReadFile(base + u"peers.tl"_q) });
	const auto chats = QJsonDocument::fromJson(manifest)
		.object()
		.value(u"chats"_q)
		.toArray();
	for (const auto &value : chats) {
		const auto peerId = value.toObject().value(u"peer_id"_q).toString();
		const auto name = u"chats/"_q + peerId + u".tl"_q;
		const auto data = ReadFile(base + name);
		if (!data.isEmpty()) {
			entries.push_back({ name, data });
		}
	}
	// Media too, so a -makereader bundle matches what the exporter appends (and
	// so the reader can serve photos/video/voice offline).
	const auto media = QJsonDocument::fromJson(manifest)
		.object()
		.value(u"media"_q)
		.toArray();
	for (const auto &value : media) {
		const auto name = value.toString();
		if (name.isEmpty()) {
			continue;
		}
		const auto data = ReadFile(base + name);
		if (!data.isEmpty()) {
			entries.push_back({ name, data });
		}
	}

	const auto out = QFileInfo(
		QDir(folder).absoluteFilePath(u"../LelegamReader.exe"_q)
	).absoluteFilePath();
	const auto ok = WriteReaderExe(Current().exePath, entries, out);
	LOG(("Reader: -makereader %1 -> %2 (%3 entries)."
		).arg(ok ? u"OK"_q : u"FAILED"_q
		).arg(out
		).arg(entries.size()));
	Core::Quit();
}

void RunSaveTest() {
	const auto &path = Current().saveTestPath;
	if (path.isEmpty()) {
		return;
	}
	const auto ok = SaveModifiedArchive(path);
	LOG(("Reader: -readersavetest %1 -> %2."
		).arg(ok ? u"OK"_q : u"FAILED"_q
		).arg(path));
	Core::Quit();
}

} // namespace Lelegam::Reader
