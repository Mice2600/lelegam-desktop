/*
Lelegam fork — Reader Mode (desktop).

An exported chat archive *is* a copy of this executable with a pack of exported
data appended to it. When the binary finds that pack in its own tail it boots as
a reader: fully offline, read-only, rendering the archive through the ordinary
Telegram UI.

Nothing above the network layer knows about any of this. Reader mode works by
answering MTProto requests locally (see reader_responder.h) instead of sending
them, so every layer above MTP::Instance is unmodified — which is precisely why
the reader looks identical to Telegram: it *is* Telegram.

Detection runs before anything else starts (Core::Launcher::prepareSettings) so
the working directory can be redirected away from the user's real tdata before
a single file is touched.
*/
#pragma once

#include "lelegam/reader/reader_tl.h" // The pack format both sides agree on.

namespace Main {
class Domain;
} // namespace Main

namespace Lelegam::Reader {

// Forces reader mode with no pack, for developing the reader without an
// exporter. Real archives are detected by their footer.
inline constexpr auto kForceArgument = "-readermode";

// `-readerpack <folder>` points the reader at an exported `lelegam_reader`
// folder (P2), instead of a pack appended to the executable (P3). Implies
// reader mode.
inline constexpr auto kPackArgument = "-readerpack";

// `-makereader <folder>` builds a single reader executable from an exported
// folder (the P3 self-copy + append, without needing a fresh export) and quits.
// A developer tool; the exporter does the same in ReaderWriter::finish().
inline constexpr auto kMakeReaderArgument = "-makereader";

// Drives the reader export writer through tdesktop's built-in synthetic
// example. The example has no TL behind it, so this exercises the writer's
// plumbing — not the archive payload, which needs a real account. Use together
// with -readermode; output lands in the reader working directory.
inline constexpr auto kExportSelfTestArgument = "-exportselftest";

// Called once from Core::Launcher before settings and the working directory
// are prepared. `exePath` is this binary, `arguments` the raw command line.
void Detect(const QString &exePath, const QStringList &arguments);

[[nodiscard]] bool Active();
[[nodiscard]] PackInfo Pack();

// Throwaway tdata location for reader mode — never the user's own. Empty when
// not in reader mode.
[[nodiscard]] QString WorkingDir();

// Opens the archive's session in place of intro/login, once the domain has
// started. No-op outside reader mode.
void StartSession(not_null<Main::Domain*> domain);

// See kExportSelfTestArgument. No-op unless that flag was passed.
void RunExportSelfTest();

// See kMakeReaderArgument. Builds the reader exe and quits; no-op otherwise.
void RunMakeReader();

// `-readersavetest <out>` runs SaveModifiedArchive to <out> and quits — a
// headless way to exercise the save path (deletions seeded via reader_deleted.txt
// in the working dir). Dev tool; needs a real appended pack. No-op otherwise.
inline constexpr auto kSaveTestArgument = "-readersavetest";
void RunSaveTest();

// Persistent per-message deletions. A message deleted in the reader is recorded
// in the working directory and filtered out on every load, so it stays gone.
void RecordDeleted(uint64 peerRaw, int64 messageId);
[[nodiscard]] bool IsDeleted(uint64 peerRaw, int64 messageId);

// True when there is at least one recorded deletion to bake in — i.e. saving a
// new archive would actually change something. Used to gate the menu action.
[[nodiscard]] bool HasPendingChanges();

// The default output path for SaveModifiedArchive: "<name> (updated).exe" beside
// the current archive. Empty outside reader mode.
[[nodiscard]] QString DefaultSavePath();

// Writes a fresh single-file archive to `outPath` with the recorded deletions
// baked in (deleted messages are removed from the pack, counts updated). The new
// file is a self-contained reader exe, same as a fresh export. The current exe is
// never touched. Returns false on any I/O failure. See the "Save changes to new
// archive" action.
[[nodiscard]] bool SaveModifiedArchive(const QString &outPath);

} // namespace Lelegam::Reader
