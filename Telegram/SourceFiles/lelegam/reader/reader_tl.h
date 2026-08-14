/*
Lelegam fork — Reader Mode: the archive pack format, shared by the exporter and
the reader. See reader_mode.h for how a pack is detected and served.

An archive stores messages and peers as the *untouched* TL the server sent, so
the reader replays them rather than re-deriving them from a lossy intermediate
form. Both sides have to agree byte for byte, so both use this header — and it
is header-only on purpose: `td_export` is a separate object library, and a
shared format definition should not create a link dependency between the two.
*/
#pragma once

#include <cstring>

#include <QtCore/QByteArray>
#include <QtCore/QFile>
#include <QtCore/QFileInfo>
#include <QtCore/QString>

namespace Lelegam::Reader {

// Bumped whenever the pack layout changes incompatibly.
inline constexpr auto kPackVersion = 1;

// Trailer written at the very end of a generated reader executable. Last so it
// can be found by seeking back from EOF whatever the size of the binary.
inline constexpr auto kFooterMagic = "LGMEND01";
inline constexpr auto kFooterMagicSize = 8;
inline constexpr auto kFooterSize = 8 + 8 + 8 + 4 + 4; // magic|offset|size|ver|crc

struct PackInfo {
	int64 offset = 0;
	int64 size = 0;
	uint32 version = 0;

	[[nodiscard]] bool empty() const {
		return (size <= 0);
	}
};

// Guards against reading a footer out of a binary that merely happens to end in
// the magic. The exporter writes exactly this, so both sides agree by
// construction rather than by convention.
[[nodiscard]] inline uint32 FooterChecksum(const PackInfo &pack) {
	return uint32(pack.offset)
		^ uint32(uint64(pack.offset) >> 32)
		^ uint32(pack.size)
		^ uint32(uint64(pack.size) >> 32)
		^ pack.version
		^ 0x4C454C45U; // "LELE"
}

// TL on the wire is boxed: constructor id first, then fields. The MTP_* helpers
// hand back *bare* values, and serialising one of those produces a buffer
// shifted by exactly one int — which parses as plausible garbage instead of
// failing loudly. Everything here boxes for you, so that cannot happen.
template <typename Type>
[[nodiscard]] mtpBuffer SerializeToBuffer(const Type &value) {
	auto result = mtpBuffer();
	if constexpr (tl::is_boxed_v<Type>) {
		value.template write<mtpBuffer>(result);
	} else {
		tl::boxed<Type>(value).template write<mtpBuffer>(result);
	}
	return result;
}

// mtpPrime is int32 and TL is little-endian. On the little-endian hosts we build
// for, a pack is a straight copy of the words. On a big-endian host we byte-swap
// each 32-bit word so the pack we write is still little-endian (matching the wire
// and any little-endian reader), and so a pack we read is interpreted correctly.
// The swap is compiled out entirely on little-endian, so there is no runtime cost
// on our targets; kPackVersion still guards a cross-endian format change.
inline void SwapWordsIfBigEndian(mtpPrime *words, int count) {
#if Q_BYTE_ORDER == Q_BIG_ENDIAN
	for (auto i = 0; i != count; ++i) {
		const auto w = quint32(words[i]);
		words[i] = mtpPrime(((w & 0x000000FFu) << 24)
			| ((w & 0x0000FF00u) << 8)
			| ((w & 0x00FF0000u) >> 8)
			| ((w & 0xFF000000u) >> 24));
	}
#else
	Q_UNUSED(words);
	Q_UNUSED(count);
#endif
}

[[nodiscard]] inline QByteArray BufferToBytes(const mtpBuffer &buffer) {
	auto result = QByteArray(
		reinterpret_cast<const char*>(buffer.constData()),
		int(buffer.size() * sizeof(mtpPrime)));
	SwapWordsIfBigEndian(
		reinterpret_cast<mtpPrime*>(result.data()),
		int(buffer.size()));
	return result;
}

[[nodiscard]] inline mtpBuffer BytesToBuffer(const QByteArray &bytes) {
	const auto count = int(bytes.size() / sizeof(mtpPrime));
	auto result = mtpBuffer(count);
	if (count > 0) {
		std::memcpy(result.data(), bytes.constData(), count * sizeof(mtpPrime));
		SwapWordsIfBigEndian(result.data(), count);
	}
	return result;
}

template <typename Type>
[[nodiscard]] QByteArray SerializeTl(const Type &value) {
	return BufferToBytes(SerializeToBuffer(value));
}

// Reverses SerializeTl. Type must be a boxed TL type (MTPMessage, MTPUser, …),
// whose read() consumes the constructor id and dispatches. `ok` reports whether
// the whole blob parsed.
template <typename Type>
[[nodiscard]] Type DeserializeTl(const QByteArray &bytes, bool *ok = nullptr) {
	const auto buffer = BytesToBuffer(bytes);
	auto from = buffer.constData();
	const auto end = from + buffer.size();
	auto result = Type();
	const auto good = result.read(from, end);
	if (ok) {
		*ok = good;
	}
	return result;
}

// The constructor id is the first word of a serialised blob. Peeking it decides
// how to interpret a record (user vs chat) before committing to a type.
[[nodiscard]] inline mtpTypeId PeekConstructor(const QByteArray &bytes) {
	return (bytes.size() >= int(sizeof(mtpPrime)))
		? mtpTypeId(*reinterpret_cast<const mtpPrime*>(bytes.constData()))
		: mtpTypeId(0);
}

// Little-endian append of the low `bytes` bytes of `value`. Everything in a
// pack is little-endian, matching the reader that consumes it.
inline void AppendLE(QByteArray &to, quint64 value, int bytes) {
	for (auto i = 0; i != bytes; ++i) {
		to.append(char((value >> (8 * i)) & 0xFF));
	}
}

[[nodiscard]] inline quint64 ReadLE(
		const QByteArray &from,
		int offset,
		int bytes) {
	auto value = quint64(0);
	for (auto i = 0; i != bytes; ++i) {
		value |= quint64(uchar(from[offset + i])) << (8 * i);
	}
	return value;
}

// Records in a pack are length-prefixed so a chat file can be walked without
// parsing it: [uint32 little-endian size][size bytes].
[[nodiscard]] inline QByteArray FrameRecord(const QByteArray &blob) {
	auto result = QByteArray();
	result.reserve(int(sizeof(quint32)) + blob.size());
	AppendLE(result, quint32(blob.size()), 4);
	result.append(blob);
	return result;
}

// P3: an appended pack is a single blob, not a folder. It bundles the same
// named files a folder pack holds (manifest.json, peers.tl, chats/<id>.tl), so
// the reader loads either the same way.
struct PackEntry {
	QString name;
	QByteArray data;
};

inline constexpr auto kPackBlobMagic = "LGMPACK1";
inline constexpr auto kPackBlobMagicSize = 8;

[[nodiscard]] inline QByteArray BuildPackBlob(
		const std::vector<PackEntry> &entries) {
	auto result = QByteArray();
	result.append(kPackBlobMagic, kPackBlobMagicSize);
	AppendLE(result, quint32(entries.size()), 4);
	for (const auto &entry : entries) {
		const auto name = entry.name.toUtf8();
		AppendLE(result, quint32(name.size()), 4);
		result.append(name);
		AppendLE(result, quint64(entry.data.size()), 8);
		result.append(entry.data);
	}
	return result;
}

[[nodiscard]] inline std::vector<PackEntry> ParsePackBlob(
		const QByteArray &blob) {
	auto result = std::vector<PackEntry>();
	const auto size = blob.size();
	if (size < kPackBlobMagicSize + 4
		|| memcmp(blob.constData(), kPackBlobMagic, kPackBlobMagicSize)) {
		return result;
	}
	auto offset = kPackBlobMagicSize;
	const auto count = ReadLE(blob, offset, 4);
	offset += 4;
	for (auto i = quint64(0); i != count; ++i) {
		if (offset + 4 > size) {
			break;
		}
		const auto nameLen = int(ReadLE(blob, offset, 4));
		offset += 4;
		if (nameLen < 0 || offset + nameLen + 8 > size) {
			break;
		}
		auto entry = PackEntry();
		entry.name = QString::fromUtf8(blob.constData() + offset, nameLen);
		offset += nameLen;
		const auto dataLen = int(ReadLE(blob, offset, 8));
		offset += 8;
		if (dataLen < 0 || offset + dataLen > size) {
			break;
		}
		entry.data = blob.mid(offset, dataLen);
		offset += dataLen;
		result.push_back(std::move(entry));
	}
	return result;
}

// Media is keyed by the photo/document id plus the requested size string, which
// is exactly what identifies a downloadable file. The reader derives the same
// key from the client's upload.getFile location, so exporter and reader agree.
struct MediaKey {
	uint64 id = 0;
	QByteArray thumbSize;
	bool valid = false;
};

[[nodiscard]] inline MediaKey MediaKeyOf(const MTPInputFileLocation &location) {
	auto result = MediaKey();
	location.match([&](const MTPDinputPhotoFileLocation &data) {
		result.id = data.vid().v;
		result.thumbSize = data.vthumb_size().v;
		result.valid = true;
	}, [&](const MTPDinputDocumentFileLocation &data) {
		result.id = data.vid().v;
		result.thumbSize = data.vthumb_size().v;
		result.valid = true;
	}, [&](const auto &) {
	});
	return result;
}

// Pack entry name for one media file. Same shape on both sides.
[[nodiscard]] inline QString MediaEntryName(
		uint64 id,
		const QByteArray &thumbSize) {
	return u"media/"_q
		+ QString::number(id)
		+ '_'
		+ QString::fromLatin1(thumbSize);
}

[[nodiscard]] inline QString MediaEntryPrefix(uint64 id) {
	return u"media/"_q + QString::number(id) + '_';
}

// The trailer ReadFooter() in reader_mode.cpp expects: magic, then little-endian
// offset (i64), size (i64), version (u32), checksum (u32).
[[nodiscard]] inline QByteArray BuildFooter(const PackInfo &pack) {
	auto result = QByteArray();
	result.append(kFooterMagic, kFooterMagicSize);
	AppendLE(result, quint64(pack.offset), 8);
	AppendLE(result, quint64(pack.size), 8);
	AppendLE(result, quint32(pack.version), 4);
	AppendLE(result, quint32(FooterChecksum(pack)), 4);
	return result;
}

// Builds a reader executable: a byte copy of `srcExePath` with `entries` packed
// and a footer appended. The copy stays a runnable binary; on launch it finds
// the footer and boots as a reader. Returns false on any I/O failure.
[[nodiscard]] inline bool WriteReaderExe(
		const QString &srcExePath,
		const std::vector<PackEntry> &entries,
		const QString &outPath) {
	const auto blob = BuildPackBlob(entries);
	if (QFile::exists(outPath) && !QFile::remove(outPath)) {
		return false;
	} else if (!QFile::copy(srcExePath, outPath)) {
		return false;
	}
	auto out = QFile(outPath);
	if (!out.open(QIODevice::Append)) {
		return false;
	}
	auto pack = PackInfo();
	pack.offset = QFileInfo(srcExePath).size();
	pack.size = blob.size();
	pack.version = kPackVersion;
	const auto footer = BuildFooter(pack);
	return (out.write(blob) == blob.size())
		&& (out.write(footer) == footer.size());
}

} // namespace Lelegam::Reader
