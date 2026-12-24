// Unit Include
#include "t-extract.h"

// QuaZip Includes
#include <quazip/quazip.h>
#include <quazip/quazipdir.h>
#include <quazip/quazipfile.h>

// TODO: Should probably be treated as a long task and support stopping

//===============================================================================================================
// TExtractError
//===============================================================================================================

//-Constructor-------------------------------------------------------------
//Private:
TExtractError::TExtractError() :
    mType(NoError)
{}

TExtractError::TExtractError(const QString& archName, Type t, const QString& s) :
    mType(t),
    mSpecific(s),
    mArchName(archName)
{}

//-Instance Functions-------------------------------------------------------------
//Public:
bool TExtractError::isValid() const { return mType != NoError; }
QString TExtractError::specific() const { return mSpecific; }
TExtractError::Type TExtractError::type() const { return mType; }
QString TExtractError::archName() const { return mArchName; }

//Private:
Qx::Severity TExtractError::deriveSeverity() const { return Qx::Critical; }
quint32 TExtractError::deriveValue() const { return mType; }
QString TExtractError::derivePrimary() const { return ERR_STRINGS.value(mType); }
QString TExtractError::deriveSecondary() const { return mArchName; }
QString TExtractError::deriveDetails() const { return mSpecific; }

class TExtract::Extractor
{
//-Class Variables-------------------------------------------------------------------------------------------------
private:
    static inline const QString ERR_CANT_CD_TEMPLATE = u"Can't cd into: %1"_s;
    static inline const QString ERR_CANT_CHANGE_TO_ZIP_FILE = u"Can't switch zip to file: %1"_s;
    static inline const QString ERR_CANT_CD_UP_TEMPLATE = u"Can't cd up from: %1"_s;
    static inline const QString ERR_CODE_TEMPLATE = u"Zip Error Code: 0x%1"_s;
    static inline constexpr quint16 ZIP_DOS_HOST_ID = 0;
    static inline constexpr quint16 ZIP_UNIX_HOST_ID = 3;
    static inline constexpr quint32 ZIP_DOS_READ_ONLY = 0x01;
    static inline constexpr quint32 ZIP_DOS_DIRECTORY = 0x10;

//-Instance Variables------------------------------------------------------------------------------------------------
private:
    // Data
    QuaZip mZip;
    QuaZipFile mCurrentZipFile;
    QuaZipDir mCurrentZipDir; // NOTE: empty string for root, only supports directories currently.
    QFile mCurrentDiskFile;
    QDir mCurrentDiskDir;

//-Constructor----------------------------------------------------------------------------------------------------------
public:
    Extractor(const QString& zipPath, const QString& zipDirPath, const QDir& destinationDir) :
        mZip(zipPath),
        mCurrentZipFile(&mZip),
        mCurrentZipDir(&mZip, sanitizeZipDirPath(zipDirPath)),
        mCurrentDiskDir(destinationDir)
    {}

//-Destructor----------------------------------------------------------------------------------------------------------
public:
    ~Extractor() { mZip.close(); }

//-Class Functions---------------------------------------------------------------------------------------------------------------
private:
    static QString sanitizeZipDirPath(const QString& zdp)
    {
        if(zdp.isEmpty() || zdp == '/')
            return u""_s;

        QString clean = zdp;
        if(clean.front() == '/')
            clean = clean.sliced(1);
        if(clean.back() == '/')
            clean.chop(1);

        return clean;
    }

//-Instance Functions------------------------------------------------------------------------------------------------------
private:
    QString zipErrorString() const
    {
        QString errStr;
        if(int err = mZip.getZipError(); err != UNZ_OK)
            errStr = ERR_CODE_TEMPLATE.arg(mZip.getZipError(), 2, 16, QChar('0'));
        return errStr;
    }

    TExtractError makeError(TExtractError::Type t, const QString& s = {}) const { return TExtractError(mZip.getZipName(), t, s); }

    TExtractError makeZipError(TExtractError::Type t,  const QString& s = {}) const
    {
        QString details = zipErrorString();
        if(!s.isEmpty())
        {
            if(!details.isEmpty())
                details.append(u"\n\n"_s);
            details.append(s);
        }
        return TExtractError(mZip.getZipName(), t, details);
    }

    TExtractError replicatePermissions(QFile& diskFileOrDir, const QuaZipFileInfo64& zipEntryInfo, bool isDir)
    {
        // Get ID of host system used to create zip
        const quint16 host = zipEntryInfo.versionCreated >> 8;

#ifdef __linux__
        // TODO: Maybe make this lambda a Qx function (under the Linux component?)?
        auto permsFromPosixMode = [](quint32 mode){
            QFile::Permissions permissions;
            if(mode & 0400) permissions |= QFile::ReadOwner;
            if(mode & 0200) permissions |= QFile::WriteOwner;
            if(mode & 0100) permissions |= QFile::ExeOwner;
            if(mode & 0040) permissions |= QFile::ReadGroup;
            if(mode & 0020) permissions |= QFile::WriteGroup;
            if(mode & 0010) permissions |= QFile::ExeGroup;
            if(mode & 0004) permissions |= QFile::ReadOther;
            if(mode & 0002) permissions |= QFile::WriteOther;
            if(mode & 0001) permissions |= QFile::ExeOther;
            return permissions;
        };

        quint32 mode = 0;
        QFile::Permissions permissions;

        // For Unix-host entries, QuaZip converts external mode bits to Qt permissions.
        if(host == ZIP_UNIX_HOST_ID)
            permissions = zipEntryInfo.getPermissions();
        else if(host == ZIP_DOS_HOST_ID)
        {
            // Synthesize libarchive-style defaults from DOS directory/read-only attributes.
            const quint32 dosAttributes = zipEntryInfo.externalAttr & 0xFF;
            mode = isDir || (dosAttributes & ZIP_DOS_DIRECTORY) ? 0775 : 0664;
            if(dosAttributes & ZIP_DOS_READ_ONLY)
                mode &= 0555;
        }

        if(!permissions)
        {
            // Fall back to 0664 when the archive does not provide a usable mode.
            if(mode == 0)
                mode = 0664;
            permissions = permsFromPosixMode(mode);
        }

        // Directories need execute permission to be traversable.
        if(isDir)
            permissions |= QFile::ExeOwner | QFile::ExeGroup | QFile::ExeOther;

        // Apply archive-derived permissions to disk file/dir
        if(!diskFileOrDir.setPermissions(permissions))
            return makeError(TExtractError::SetFilePermissions, diskFileOrDir.fileName());
#elif defined(_WIN32)
        // Directory traversal already handles directory entries; only DOS read-only affects Qt permissions here.
        Q_UNUSED(isDir);

        // DOS attributes occupy the low byte of externalAttr.
        const quint32 dosAttributes = zipEntryInfo.externalAttr & 0xFF;
        if(host == ZIP_DOS_HOST_ID && (dosAttributes & ZIP_DOS_READ_ONLY))
        {
            // Preserve existing permissions while removing write access for read-only entries.
            QFile::Permissions permissions = diskFileOrDir.permissions();
            permissions &= ~(QFile::WriteOwner | QFile::WriteUser | QFile::WriteGroup | QFile::WriteOther);
            if(!diskFileOrDir.setPermissions(permissions))
                return makeError(TExtractError::SetFilePermissions, diskFileOrDir.fileName());
        }
#else
        static_assert(false, "Unsupported operating system");
#endif
        return TExtractError();
    }

    bool diskCdDown(const QString& subFolder)
    {
        if(!mCurrentDiskDir.exists(subFolder) && !mCurrentDiskDir.mkdir(subFolder))
            return false;

        return mCurrentDiskDir.cd(subFolder);
    }

    // This could also take std::optional<QuaZipFileInfo64>, but the folder info we need to pass will always be valid
    // when present, so mind as well take the small perf gain of using a pointer
    TExtractError processDir(const QuaZipFileInfo64* dirInfo = nullptr)
    {
        // Move to dir, unless processing root
        if(dirInfo)
        {
            QString dName = dirInfo->name;
            if(!mCurrentZipDir.cd(dName))
                return makeZipError(TExtractError::PathError, ERR_CANT_CD_TEMPLATE.arg(dName));
            if(!diskCdDown(dName))
                return makeError(TExtractError::MakePath, dName);
        }

        // Process files
        const QList<QuaZipFileInfo64> files = mCurrentZipDir.entryInfoList64(QDir::Files);
        for(const QuaZipFileInfo64& f : files)
            if(auto err = processFile(f); err.isValid())
                return err;

        // Process sub-folders
        const QList<QuaZipFileInfo64> subFolders = mCurrentZipDir.entryInfoList64(QDir::Dirs);
        for(const QuaZipFileInfo64& sf : subFolders)
            if(auto err = processDir(&sf); err.isValid())
                return err;

        // Replicate zip dir perms on disk then return to parent dir, unless root
        if(dirInfo)
        {
            QFile dirAsFile(mCurrentDiskDir.absolutePath());
            if(auto err = replicatePermissions(dirAsFile, *dirInfo, true); err.isValid())
                return err;

            if(!mCurrentZipDir.cdUp())
                return makeZipError(TExtractError::PathError, ERR_CANT_CD_UP_TEMPLATE.arg(mCurrentZipDir.path()));

            if(!mCurrentDiskDir.cdUp())
                return makeError(TExtractError::PathError, ERR_CANT_CD_UP_TEMPLATE.arg(mCurrentZipDir.path()));
        }

        return TExtractError();
    }

    TExtractError processFile(const QuaZipFileInfo64& fileInfo)
    {
        QString fName = fileInfo.name;

        /* Change to archive file
         * TODO: This is a workaround due to QuaZipDir::filePath()'s naive implementation. It will return a path leading with './'
         * when at the root, which is the incompatible with every other QuaZip facility and therefore cannot be used with
         * QuaZip::setCurrentFile(), which breaks extraction for root files. So intead we treat the root as a special case and just
         * supply the prefixless path directly instead of using the directory object.
         *
         * See: https://github.com/stachenov/quazip/issues/269
         */
        const QString properZipPath = mCurrentZipDir.isRoot() ? fName : mCurrentZipDir.filePath(fName);
        if(!mZip.setCurrentFile(properZipPath))
            return makeZipError(TExtractError::PathError, ERR_CANT_CHANGE_TO_ZIP_FILE.arg(fName));

        // Open archive file and read data
        if(!mCurrentZipFile.open(QIODevice::ReadOnly))
            return makeZipError(TExtractError::OpenArchiveFile);

        QByteArray fileData = mCurrentZipFile.readAll();
        mCurrentZipFile.close();

        // Change to disk file
        mCurrentDiskFile.setFileName(mCurrentDiskDir.absoluteFilePath(fName));

        // Open disk file and write data
        if(!mCurrentDiskFile.open(QIODevice::WriteOnly))
            return makeError(TExtractError::OpenDiskFile, mCurrentDiskFile.errorString());

        if(mCurrentDiskFile.write(fileData) != fileData.size())
            return makeError(TExtractError::WriteDiskFile, mCurrentDiskFile.fileName());

        mCurrentDiskFile.close();

        return replicatePermissions(mCurrentDiskFile, fileInfo, false);
    }

public:
    TExtractError extract()
    {
        // Open archive
        if(!mZip.open(QuaZip::mdUnzip))
            return makeZipError(TExtractError::OpenArchive);

        // Ensure zip sub-folder is valid
        if(!mCurrentZipDir.exists())
            return makeZipError(TExtractError::InvalidSubPath);

        // Ensure root destination folder is present
        if(!mCurrentDiskDir.mkpath(u"."_s))
            return makeError(TExtractError::MakePath);

        // Recurse
        TExtractError err = processDir();

         // Check for general zip error
        if(!err.isValid() && mZip.getZipError() != UNZ_OK)
            err = makeZipError(TExtractError::GeneralZip);

        return err;
    }
};

//===============================================================================================================
// TExtract
//===============================================================================================================

//-Constructor--------------------------------------------------------------------
//Public:
TExtract::TExtract(Core& core) :
    Task(core)
{}

//-Instance Functions-------------------------------------------------------------
//Public:
QString TExtract::name() const { return NAME; }
QStringList TExtract::members() const
{
    QStringList ml = Task::members();
    ml.append(u".archivePath() = \""_s + mArchivePath + u"\""_s);
    ml.append(u".pathInArchive() = \""_s + mPathInArchive + u"\""_s);
    ml.append(u".destinationPath() = \""_s + mDestinationPath + u"\""_s);
    return ml;
}

QString TExtract::archivePath() const { return mArchivePath; }
QString TExtract::pathInArchive() const { return mPathInArchive; }
QString TExtract::destinationPath() const { return mDestinationPath; }

void TExtract::setArchivePath(QString path) { mArchivePath = path; }
void TExtract::setPathInArchive(QString path) { mPathInArchive = path; }
void TExtract::setDestinationPath(QString path) { mDestinationPath = path; }

void TExtract::perform()
{
    // Log string
    QFileInfo archiveFileInfo(mArchivePath);
    logEvent(LOG_EVENT_EXTRACTING_ARCHIVE.arg(archiveFileInfo.fileName()));

    // Extract archive
    Extractor extractor(mArchivePath, mPathInArchive, mDestinationPath);
    TExtractError ee = extractor.extract();
    if(ee.isValid())
        postDirective<DError>(ee);

    complete(ee);
}
