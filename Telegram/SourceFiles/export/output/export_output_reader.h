/*
Lelegam fork — export format that feeds the offline reader.

Writes the archive as the untouched TL the server sent: one length-prefixed
record per message, plus the peers they refer to. The reader replays those
through its local MTProto responder, so nothing is re-derived and nothing is
lost in translation — see lelegam/reader/reader_mode.h.

This stage emits a plain folder. Folding it into the reader executable is a
later step; keeping it inspectable first means the data can be verified
independently of the reader that consumes it.
*/
#pragma once

#include "export/output/export_output_abstract.h"
#include "export/output/export_output_file.h"
#include "export/export_settings.h"
#include "export/data/export_data_types.h"

namespace Export {
namespace Output {

class ReaderWriter : public AbstractWriter {
public:
	Format format() override {
		return Format::Reader;
	}

	Result start(
		const Settings &settings,
		const Environment &environment,
		Stats *stats) override;

	Result writePersonal(const Data::PersonalInfo &data) override;

	Result writeUserpicsStart(const Data::UserpicsInfo &data) override;
	Result writeUserpicsSlice(const Data::UserpicsSlice &data) override;
	Result writeUserpicsEnd() override;

	Result writeStoriesStart(const Data::StoriesInfo &data) override;
	Result writeStoriesSlice(const Data::StoriesSlice &data) override;
	Result writeStoriesEnd() override;

	Result writeProfileMusicStart(const Data::ProfileMusicInfo &data) override;
	Result writeProfileMusicSlice(
		const Data::ProfileMusicSlice &data) override;
	Result writeProfileMusicEnd() override;

	Result writeContactsList(const Data::ContactsList &data) override;

	Result writeSessionsList(const Data::SessionsList &data) override;

	Result writeOtherData(const Data::File &data) override;

	Result writeDialogsStart(const Data::DialogsInfo &data) override;
	Result writeDialogStart(const Data::DialogInfo &data) override;
	Result writeDialogSlice(const Data::MessagesSlice &data) override;
	Result writeDialogEnd() override;
	Result writeDialogsEnd() override;

	Result finish() override;

	QString mainFilePath() override;

private:
	struct ChatEntry {
		PeerId peerId = 0;
		QByteArray name;
		QByteArray type;
		QString file;
		int messages = 0;
	};

	[[nodiscard]] QString pathFor(const QString &relative) const;
	[[nodiscard]] Result writeManifest();
	[[nodiscard]] Result writePeers();
	void collectMedia(const Data::Message &message);
	[[nodiscard]] bool writeReaderExe();
	// Once the single exe carries everything, delete every other file in the
	// export folder so the deliverable really is one portable executable.
	void cleanupExportFolder();

	Settings _settings;
	Environment _environment;
	Stats *_stats = nullptr;

	QString _folder;

	// Deduplicated across every slice: the same user shows up in many chats,
	// and an archive should carry one copy of them.
	std::map<PeerId, QByteArray> _peers;

	std::vector<ChatEntry> _chats;
	std::optional<ChatEntry> _current;
	std::unique_ptr<File> _currentFile;

	// Media the archive serves back, keyed by pack entry name
	// ("media/<id>_<size>"), deduplicated across the whole export.
	std::map<QString, QByteArray> _media;

	PeerId _selfId = 0;
	QByteArray _selfName;
	int _totalMessages = 0;
	int _skippedMessages = 0;
	bool _exeWritten = false;

};

} // namespace Output
} // namespace Export
