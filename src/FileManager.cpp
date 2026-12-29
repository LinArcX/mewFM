/**
 * @file FileManager.cpp
 * @brief Implements the FileManager class.
 *
 * Covers directory listing, navigation, copy/move/trash/restore, archive
 * extraction, filtering, sorting, and the chunked file-operation state
 * machine.
 */

#include "FileManager.hpp"

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <fcntl.h>
#include <fstream>
#include <filesystem>
#include <pwd.h>
#include <signal.h>
#include <string>
#include <sys/stat.h>
#include <sys/wait.h>
#include <system_error>
#include <unistd.h>

namespace fs = std::filesystem;

std::string FileManager::trashRootDir()
{
  const char* xdg = std::getenv("XDG_DATA_HOME");
  if (xdg != nullptr && xdg[0] != '\0')
  {
    return std::string(xdg) + "/Trash";
  }
  const char* home = std::getenv("HOME");
  if (home == nullptr)
  {
    return std::string();
  }
  return std::string(home) + "/.local/share/Trash";
}


/**
 * @brief Returns the current local time as an ISO 8601 string.
 * @return Timestamp in "YYYY-MM-DDTHH:MM:SS" format, or an empty string
 *         if localtime_r() fails.
 */
static std::string currentIsoDateTime()
{
  std::time_t now = std::time(nullptr);
  struct tm tmBuf;
  if (localtime_r(&now, &tmBuf) == nullptr)
  {
    return std::string();
  }
  char buf[32];
  std::strftime(buf, sizeof(buf), "%Y-%m-%dT%H:%M:%S", &tmBuf);
  return std::string(buf);
}

/**
 * @brief Returns the persisted copy/move history file path.
 * @return "$XDG_CONFIG_HOME/mewFM/history", or "$HOME/.config/mewFM/history".
 */
static std::string historyFilePathForFileManager()
{
  const char* xdg = std::getenv("XDG_CONFIG_HOME");
  std::string base;
  if (xdg != nullptr && xdg[0] != '\0')
  {
    base = xdg;
  }
  else
  {
    const char* home = std::getenv("HOME");
    base = (home != nullptr) ? std::string(home) + "/.config" : ".";
  }
  return base + "/mewFM/history";
}

/**
 * @brief Percent-encodes @p s for use in a .trashinfo Path= field.
 *
 * Follows the freedesktop.org trash specification: unreserved characters
 * (A-Z, a-z, 0-9, and - _ . ~) are kept as-is; '/' is preserved as the
 * path separator; every other byte is encoded as %XX with uppercase hex.
 *
 * @param s String to encode.
 * @return Percent-encoded string.
 */
static std::string trashPercentEncode(const std::string& s)
{
  static const char* hex = "0123456789ABCDEF";
  std::string out;
  out.reserve(s.size());
  for (size_t i = 0; i < s.size(); i++)
  {
    const unsigned char c = static_cast<unsigned char>(s[i]);
    const bool unreserved =
      (c >= 'A' && c <= 'Z') ||
      (c >= 'a' && c <= 'z') ||
      (c >= '0' && c <= '9') ||
      c == '-' || c == '_' || c == '.' || c == '~' || c == '/';
    if (unreserved)
    {
      out.push_back(static_cast<char>(c));
    }
    else
    {
      out.push_back('%');
      out.push_back(hex[(c >> 4) & 0x0F]);
      out.push_back(hex[c & 0x0F]);
    }
  }
  return out;
}

/**
 * @brief Decodes a percent-encoded .trashinfo Path= value.
 *
 * Malformed escapes (e.g. "%ZZ" or a truncated "%2") are passed through
 * unchanged, so decoding a legacy non-encoded value is a no-op for any
 * path that does not contain a literal "%XX" hex pair.
 *
 * @param s Percent-encoded string.
 * @return Decoded string.
 */
static std::string trashPercentDecode(const std::string& s)
{
  std::string out;
  out.reserve(s.size());
  for (size_t i = 0; i < s.size(); i++)
  {
    if (s[i] == '%' && i + 2 < s.size())
    {
      int hi = -1;
      int lo = -1;
      const char h = s[i + 1];
      const char l = s[i + 2];
      if (h >= '0' && h <= '9') hi = h - '0';
      else if (h >= 'a' && h <= 'f') hi = h - 'a' + 10;
      else if (h >= 'A' && h <= 'F') hi = h - 'A' + 10;
      if (l >= '0' && l <= '9') lo = l - '0';
      else if (l >= 'a' && l <= 'f') lo = l - 'a' + 10;
      else if (l >= 'A' && l <= 'F') lo = l - 'A' + 10;
      if (hi >= 0 && lo >= 0)
      {
        out.push_back(static_cast<char>((hi << 4) | lo));
        i += 2;
        continue;
      }
    }
    out.push_back(s[i]);
  }
  return out;
}

/**
 * @brief Finds a name in @p dir that does not collide with an existing entry.
 * @param dir  Directory to search.
 * @param name Preferred file name.
 * @return Unique name (possibly with " (N)" suffix), or an empty string
 *         if no unique name could be produced.
 */
static std::string uniqueNameIn(const std::string& dir, const std::string& name)
{
  std::error_code ec;
  if (!fs::exists(fs::path(dir) / name, ec))
  {
    return name;
  }
  size_t dot = name.find_last_of('.');
  std::string stem = name;
  std::string ext;
  if (dot != std::string::npos && dot != 0)
  {
    stem = name.substr(0, dot);
    ext = name.substr(dot);
  }
  for (int i = 2; i < 1000; i++)
  {
    std::string candidate = stem + " (" + std::to_string(i) + ")" + ext;
    if (!fs::exists(fs::path(dir) / candidate, ec))
    {
      return candidate;
    }
  }
  return std::string();
}

/**
 * @brief Returns a lowercase copy of @p s.
 * @param s Input string.
 * @return Lowercase copy.
 */
static std::string lowercaseCopy(const std::string& s)
{
  std::string out = s;
  for (char& c : out)
  {
    c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  }
  return out;
}

/**
 * @brief Checks whether @p s ends with @p suffix.
 * @param s      Input string.
 * @param suffix Suffix to test (null-terminated).
 * @return True if @p s ends with @p suffix.
 */
static std::string atomicTempName(const std::string& name)
{
  std::string base = name;
  if (base.empty())
  {
    base = "item";
  }
  return ".mewfm-atomic-" + base;
}

static bool endsWith(const std::string& s, const char* suffix)
{
  size_t sl = std::strlen(suffix);
  if (s.size() < sl)
  {
    return false;
  }
  return s.compare(s.size() - sl, sl, suffix) == 0;
}

/**
 * @brief Fork/exec @p args and wait for the child to exit.
 * @param args argv-style vector (must be non-empty; args[0] is the program).
 * @return True if the child exited with status 0, false otherwise.
 */
static bool runCommand(const std::vector<std::string>& args)
{
  if (args.empty())
  {
    return false;
  }
  struct sigaction oldAction;
  struct sigaction newAction;
  std::memset(&newAction, 0, sizeof(newAction));
  newAction.sa_handler = SIG_DFL;
  sigemptyset(&newAction.sa_mask);
  if (sigaction(SIGCHLD, &newAction, &oldAction) != 0)
  {
    return false;
  }
  pid_t pid = fork();
  if (pid < 0)
  {
    sigaction(SIGCHLD, &oldAction, nullptr);
    return false;
  }
  if (pid == 0)
  {
    std::vector<char*> argv;
    for (size_t i = 0; i < args.size(); i++)
    {
      argv.push_back(const_cast<char*>(args[i].c_str()));
    }
    argv.push_back(nullptr);
    execvp(argv[0], argv.data());
    _exit(127);
  }
  int status = 0;
  pid_t waited = waitpid(pid, &status, 0);
  sigaction(SIGCHLD, &oldAction, nullptr);
  if (waited != pid)
  {
    return false;
  }
  return WIFEXITED(status) && WEXITSTATUS(status) == 0;
}

bool FileManager::isArchive(const std::string& name)
{
  std::string lower = lowercaseCopy(name);
  return endsWith(lower, ".tar")     ||
         endsWith(lower, ".tar.gz")  ||
         endsWith(lower, ".tgz")     ||
         endsWith(lower, ".tar.bz2") ||
         endsWith(lower, ".tbz2")    ||
         endsWith(lower, ".tar.xz")  ||
         endsWith(lower, ".txz")     ||
         endsWith(lower, ".zip");
}

FileManager::FileManager()
{
  loadPath(fs::current_path().string());
}

void FileManager::resetTo(const std::string& path)
{
  m_backStack.clear();
  m_forwardStack.clear();
  loadPath(path);
}

bool FileManager::loadPath(const std::string& path)
{
  std::error_code ec;
  if (!fs::is_directory(path, ec))
  {
    return false;
  }
  m_currentPath = path;
  m_allEntries.clear();
  fs::directory_iterator it(path, ec);
  if (ec)
  {
    return false;
  }
  for (const auto& dirEntry : it)
  {
    const fs::path& p = dirEntry.path();
    std::string name = p.filename().string();
    if (!m_showHidden && !name.empty() && name[0] == '.')
    {
      continue;
    }
    Entry entry;
    if (buildEntry(p.string(), name, entry))
    {
      m_allEntries.push_back(entry);
    }
  }

  applyFilter();
  return true;
}

void FileManager::setShowHidden(bool show)
{
  if (m_showHidden == show)
  {
    return;
  }
  m_showHidden = show;
  loadPath(m_currentPath);
}

bool FileManager::showHidden() const
{
  return m_showHidden;
}

void FileManager::setFollowSymlinks(bool follow)
{
  if (m_followSymlinks == follow)
  {
    return;
  }
  m_followSymlinks = follow;
}

bool FileManager::followSymlinks() const
{
  return m_followSymlinks;
}

bool FileManager::setPath(const std::string& path)
{
  if (path == m_currentPath)
  {
    return true;
  }
  std::string old = m_currentPath;
  if (!loadPath(path))
  {
    return false;
  }
  m_backStack.push_back(old);
  m_forwardStack.clear();
  return true;
}

bool FileManager::createDirectory(const std::string& name)
{
  if (name.empty() || name == "." || name == "..")
  {
    return false;
  }
  if (name.find('/') != std::string::npos)
  {
    return false;
  }
  std::error_code ec;
  fs::path full = fs::path(m_currentPath) / name;
  if (!fs::create_directory(full, ec))
  {
    return false;
  }
  return loadPath(m_currentPath);
}

bool FileManager::createFile(const std::string& name)
{
  if (name.empty() || name == "." || name == "..")
  {
    return false;
  }
  if (name.find('/') != std::string::npos)
  {
    return false;
  }
  std::error_code ec;
  fs::path full = fs::path(m_currentPath) / name;
  if (fs::exists(full, ec))
  {
    return false;
  }
  std::ofstream out(full.string());
  if (!out)
  {
    return false;
  }
  out.close();
  return loadPath(m_currentPath);
}

bool FileManager::renameEntry(const std::string& oldName, const std::string& newName)
{
  if (oldName.empty() || newName.empty())
  {
    return false;
  }
  if (oldName == "." || oldName == ".." || newName == "." || newName == "..")
  {
    return false;
  }
  if (oldName.find('/') != std::string::npos || newName.find('/') != std::string::npos)
  {
    return false;
  }
  if (oldName == newName)
  {
    return true;
  }
  std::error_code ec;
  fs::path oldFull = fs::path(m_currentPath) / oldName;
  fs::path newFull = fs::path(m_currentPath) / newName;
  if (!fs::exists(oldFull, ec))
  {
    return false;
  }
  if (fs::exists(newFull, ec))
  {
    return false;
  }
  fs::rename(oldFull, newFull, ec);
  if (ec)
  {
    return false;
  }
  return loadPath(m_currentPath);
}

bool FileManager::deleteEntry(const std::string& name)
{
  if (name.empty())
  {
    return false;
  }
  if (name == "." || name == "..")
  {
    return false;
  }
  if (name.find('/') != std::string::npos)
  {
    return false;
  }
  std::error_code ec;
  fs::path full = fs::path(m_currentPath) / name;
  if (!fs::exists(full, ec))
  {
    return false;
  }
  fs::remove_all(full, ec);
  if (ec)
  {
    return false;
  }
  return loadPath(m_currentPath);
}

bool FileManager::copyEntries(const std::vector<std::string>& names)
{
  if (names.empty())
  {
    return false;
  }
  std::error_code ec;
  for (size_t i = 0; i < names.size(); i++)
  {
    const std::string& name = names[i];
    if (name.empty() || name == "." || name == "..")
    {
      return false;
    }
    if (name.find('/') != std::string::npos)
    {
      return false;
    }
    fs::path full = fs::path(m_currentPath) / name;
    if (!fs::exists(full, ec))
    {
      return false;
    }
  }
  m_clipboardNames = names;
  m_clipboardSource = m_currentPath;
  m_clipboardMode = ClipboardMode::Copy;
  return true;
}

bool FileManager::trashEntry(const std::string& name)
{
  if (name.empty() || name == "." || name == "..")
  {
    return false;
  }
  if (name.find('/') != std::string::npos)
  {
    return false;
  }
  std::error_code ec;
  fs::path src = fs::path(m_currentPath) / name;
  if (!fs::exists(src, ec))
  {
    return false;
  }
  std::string root = trashRootDir();
  if (root.empty())
  {
    return false;
  }
  fs::path filesDir = fs::path(root) / "files";
  fs::path infoDir = fs::path(root) / "info";
  fs::create_directories(filesDir, ec);
  if (ec)
  {
    return false;
  }
  fs::create_directories(infoDir, ec);
  if (ec)
  {
    return false;
  }
  std::string uniqueName = uniqueNameIn(filesDir.string(), name);
  if (uniqueName.empty())
  {
    return false;
  }
  fs::path dst = filesDir / uniqueName;
  fs::rename(src, dst, ec);
  if (ec)
  {
    ec.clear();
    fs::copy(src, dst, fs::copy_options::recursive | fs::copy_options::copy_symlinks, ec);
    if (ec)
    {
      return false;
    }
    fs::remove_all(src, ec);
    if (ec)
    {
      return false;
    }
  }
  fs::path infoDst = infoDir / (uniqueName + ".trashinfo");
  std::ofstream out(infoDst.string());
  if (out)
  {
    out << "[Trash Info]\n";
    out << "Path=" << trashPercentEncode(fs::absolute(src, ec).string()) << "\n";
    out << "DeletionDate=" << currentIsoDateTime() << "\n";
  }
  return loadPath(m_currentPath);
}

/**
 * @brief Changes the permission bits of an entry in the current directory.
 *
 * Uses chmod() on the entry itself; for symlinks the operation applies to
 * the link target, matching the behaviour of the chmod(1) utility.
 *
 * @param name Name of the entry (no path separators).
 * @param mode New permission bits; only the low 12 bits are applied.
 * @return True on success.
 */
bool FileManager::setPermissions(const std::string& name, unsigned int mode)
{
  if (name.empty() || name == "." || name == "..")
  {
    return false;
  }
  if (name.find('/') != std::string::npos)
  {
    return false;
  }
  const unsigned int bits = mode & 07777u;
  std::error_code ec;
  fs::path full = fs::path(m_currentPath) / name;
  if (!fs::exists(full, ec))
  {
    return false;
  }
  if (::chmod(full.c_str(), static_cast<mode_t>(bits)) != 0)
  {
    return false;
  }
  return loadPath(m_currentPath);
}

bool FileManager::extractArchive(const std::string& name)
{
  if (name.empty() || name == "." || name == "..")
  {
    return false;
  }
  if (name.find('/') != std::string::npos)
  {
    return false;
  }
  std::error_code ec;
  fs::path full = fs::path(m_currentPath) / name;
  if (!fs::is_regular_file(full, ec))
  {
    return false;
  }
  std::string lower = lowercaseCopy(name);
  std::vector<std::string> args;
  if (endsWith(lower, ".zip"))
  {
    args.push_back("unzip");
    args.push_back("-o");
    args.push_back(full.string());
    args.push_back("-d");
    args.push_back(m_currentPath);
  }
  else if (endsWith(lower, ".tar")     ||
           endsWith(lower, ".tar.gz")  ||
           endsWith(lower, ".tgz")     ||
           endsWith(lower, ".tar.bz2") ||
           endsWith(lower, ".tbz2")    ||
           endsWith(lower, ".tar.xz")  ||
           endsWith(lower, ".txz"))
  {
    args.push_back("tar");
    args.push_back("-xf");
    args.push_back(full.string());
    args.push_back("-C");
    args.push_back(m_currentPath);
  }
  else
  {
    return false;
  }
  if (!runCommand(args))
  {
    return false;
  }
  return loadPath(m_currentPath);
}

/**
 * @brief Reads the "Path=" field from a .trashinfo file.
 * @param trashName Name of the file inside the trash's files/ directory.
 * @param outPath   Output parameter receiving the original path.
 * @return True on success, false if the .trashinfo is missing or malformed.
 */
static bool readTrashOriginalPath(const std::string& trashName, std::string& outPath)
{
  std::string root = FileManager::trashRootDir();
  if (root.empty())
  {
    return false;
  }
  fs::path infoPath = fs::path(root) / "info" / (trashName + ".trashinfo");
  std::ifstream in(infoPath.string());
  if (!in)
  {
    return false;
  }
  std::string line;
  while (std::getline(in, line))
  {
    if (line.size() >= 5 && line.compare(0, 5, "Path=") == 0)
    {
      outPath = trashPercentDecode(line.substr(5));
      return !outPath.empty();
    }
  }
  return false;
}

bool FileManager::isRestoreConflict(const std::string& trashName) const
{
  if (trashName.empty() || trashName.find('/') != std::string::npos)
  {
    return false;
  }
  std::string originalPath;
  if (!readTrashOriginalPath(trashName, originalPath))
  {
    return false;
  }
  std::error_code ec;
  return fs::exists(originalPath, ec);
}

bool FileManager::restoreEntry(const std::string& trashName, bool overwrite)
{
  if (trashName.empty() || trashName.find('/') != std::string::npos)
  {
    return false;
  }
  std::string originalPath;
  if (!readTrashOriginalPath(trashName, originalPath))
  {
    return false;
  }
  std::string root = trashRootDir();
  if (root.empty())
  {
    return false;
  }
  std::error_code ec;
  fs::path src = fs::path(root) / "files" / trashName;
  if (!fs::exists(src, ec))
  {
    return false;
  }
  fs::path dst(originalPath);
  if (fs::exists(dst, ec))
  {
    if (!overwrite)
    {
      return false;
    }
    fs::remove_all(dst, ec);
    if (ec)
    {
      return false;
    }
  }
  fs::path parent = dst.parent_path();
  if (!parent.empty())
  {
    fs::create_directories(parent, ec);
    if (ec)
    {
      return false;
    }
  }
  fs::rename(src, dst, ec);
  if (ec)
  {
    return false;
  }
  fs::path infoPath = fs::path(root) / "info" / (trashName + ".trashinfo");
  fs::remove(infoPath, ec);
  return loadPath(m_currentPath);
}

bool FileManager::emptyTrash()
{
  std::string root = trashRootDir();
  if (root.empty())
  {
    return false;
  }
  std::error_code ec;
  fs::path filesDir = fs::path(root) / "files";
  fs::path infoDir = fs::path(root) / "info";
  fs::remove_all(filesDir, ec);
  ec.clear();
  fs::remove_all(infoDir, ec);
  ec.clear();
  fs::create_directories(filesDir, ec);
  if (ec)
  {
    return false;
  }
  fs::create_directories(infoDir, ec);
  if (ec)
  {
    return false;
  }
  return loadPath(m_currentPath);
}

bool FileManager::cutEntries(const std::vector<std::string>& names)
{
  if (names.empty())
  {
    return false;
  }
  std::error_code ec;
  for (size_t i = 0; i < names.size(); i++)
  {
    const std::string& name = names[i];
    if (name.empty() || name == "." || name == "..")
    {
      return false;
    }
    if (name.find('/') != std::string::npos)
    {
      return false;
    }
    fs::path full = fs::path(m_currentPath) / name;
    if (!fs::exists(full, ec))
    {
      return false;
    }
  }
  m_clipboardNames = names;
  m_clipboardSource = m_currentPath;
  m_clipboardMode = ClipboardMode::Cut;
  return true;
}

/**
 * @brief Returns the current CLOCK_MONOTONIC time in seconds.
 * @return Monotonic time, or 0.0 if clock_gettime() fails.
 */
static double monotonicSeconds()
{
  struct timespec ts;
  if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0)
  {
    return 0.0;
  }
  return static_cast<double>(ts.tv_sec) + static_cast<double>(ts.tv_nsec) * 1e-9;
}

/**
 * @brief Tests whether two paths live on the same filesystem.
 * @param a First path.
 * @param b Second path.
 * @return True if both paths stat() successfully and share st_dev.
 */
static bool sameDevice(const std::string& a, const std::string& b)
{
  struct stat sa;
  struct stat sb;
  if (::stat(a.c_str(), &sa) != 0)
  {
    return false;
  }
  if (::stat(b.c_str(), &sb) != 0)
  {
    return false;
  }
  return sa.st_dev == sb.st_dev;
}

void FileManager::clearFileOp()
{
  m_opKind = FileOpKind::None;
  m_opStage = FileOpStage::None;
  m_opLabel.clear();
  m_opSrcDir.clear();
  m_opDstDir.clear();
  m_opTopNames.clear();
  m_opFiles.clear();
  m_opSymlinks.clear();
  m_opDirs.clear();
  m_opBuffer.clear();
  m_opDirIndex = 0;
  m_opFileIndex = 0;
  m_opSymlinkIndex = 0;
  m_opDeleteIndex = 0;
  m_opRenameIndex = 0;
  m_opTotalBytes = 0;
  m_opDoneBytes = 0;
  m_opSrcFd = -1;
  m_opDstFd = -1;
  m_opFailed = false;
  m_opPaused = false;
  m_opCancelled = false;
  m_opCreatedPaths.clear();
  m_opProgress = FileOpProgress();
}

void FileManager::trackCreatedEntry(const std::string& createdPath)
{
  if (!createdPath.empty())
  {
    m_opCreatedPaths.push_back(createdPath);
  }
}

void FileManager::rollbackCreatedEntries()
{
  std::error_code ec;
  for (size_t i = 0; i < m_opCreatedPaths.size(); i++)
  {
    fs::remove_all(fs::path(m_opCreatedPaths[i]), ec);
    ec.clear();
  }
  m_opCreatedPaths.clear();
}

bool FileManager::commitAtomic()
{
  std::error_code ec;
  for (size_t i = 0; i < m_opTopNames.size(); i++)
  {
    if (m_opCancelled)
    {
      return false;
    }
    fs::path tempPath = fs::path(m_opDstDir) / atomicTempName(m_opTopNames[i]);
    fs::path dstPath = fs::path(m_opDstDir) / m_opTopNames[i];
    if (!fs::exists(tempPath, ec))
    {
      ec.clear();
      continue;
    }
    if (fs::exists(dstPath, ec))
    {
      return false;
    }
    fs::rename(tempPath, dstPath, ec);
    if (ec)
    {
      return false;
    }
    m_opCreatedPaths.push_back(dstPath.string());
    m_opProgress.src = m_opSrcDir;
    m_opProgress.dst = m_opDstDir;
  }
  return true;
}

void FileManager::setFileOpCancelled(bool cancel)
{
  if (!m_opProgress.active)
  {
    return;
  }
  if (m_opCancelled == cancel)
  {
    return;
  }
  m_opCancelled = cancel;
}

bool FileManager::fileOpCancelled() const
{
  return m_opCancelled;
}

void FileManager::closeFileOpFds()
{
  if (m_opSrcFd >= 0)
  {
    ::close(m_opSrcFd);
    m_opSrcFd = -1;
  }
  if (m_opDstFd >= 0)
  {
    ::close(m_opDstFd);
    m_opDstFd = -1;
  }
}

bool FileManager::collectDirPlan(const std::string& srcRoot, const std::string& dstRoot)
{
  struct DirPair
  {
    fs::path src;
    fs::path dst;
  };
  std::vector<DirPair> stack;
  DirPair root;
  root.src = fs::path(srcRoot);
  root.dst = fs::path(dstRoot);
  stack.push_back(root);
  m_opDirs.push_back(dstRoot);

  std::error_code ec;
  while (!stack.empty())
  {
    DirPair cur = stack.back();
    stack.pop_back();
    fs::directory_iterator it(cur.src, ec);
    if (ec)
    {
      return false;
    }
    for (const auto& entry : it)
    {
      const fs::path& p = entry.path();
      std::string name = p.filename().string();
      fs::path d = cur.dst / name;
      if (entry.is_symlink())
      {
        FileOpSymlink link;
        link.src = p.string();
        link.dst = d.string();
        m_opSymlinks.push_back(link);
        ec.clear();
        continue;
      }
      if (fs::is_directory(p, ec))
      {
        m_opDirs.push_back(d.string());
        DirPair sub;
        sub.src = p;
        sub.dst = d;
        stack.push_back(sub);
      }
      else if (fs::is_regular_file(p, ec))
      {
        std::uintmax_t sz = fs::file_size(p, ec);
        if (ec)
        {
          ec.clear();
          sz = 0;
        }
        FileOpFile f;
        f.src = p.string();
        f.dst = d.string();
        f.size = static_cast<unsigned long long>(sz);
        m_opFiles.push_back(f);
        m_opTotalBytes += f.size;
      }
      ec.clear();
    }
  }
  return true;
}

bool FileManager::buildFileOpPlan(const std::string& srcDir,
                                  const std::string& dstDir,
                                  const std::vector<std::string>& names,
                                  bool moveMode)
{
  std::error_code ec;
  for (size_t i = 0; i < names.size(); i++)
  {
    const std::string& name = names[i];
    if (name.empty() || name == "." || name == ".." ||
        name.find('/') != std::string::npos)
    {
      return false;
    }
    fs::path src = fs::path(srcDir) / name;
    const fs::file_status srcStatus = fs::symlink_status(src, ec);
    if (ec || srcStatus.type() == fs::file_type::not_found)
    {
      return false;
    }
    const bool srcIsLink = fs::is_symlink(srcStatus);

    std::string dstName = name;
    if (!moveMode)
    {
      dstName = uniqueNameIn(dstDir, name);
      if (dstName.empty())
      {
        return false;
      }
    }
    std::string srcStr = src.string();
    if (dstDir.size() > srcStr.size() &&
        dstDir.compare(0, srcStr.size(), srcStr) == 0 &&
        dstDir[srcStr.size()] == '/')
    {
      return false;
    }
    fs::path atomicDst = fs::path(dstDir) / atomicTempName(dstName);

    if (srcIsLink)
    {
      FileOpSymlink link;
      link.src = src.string();
      link.dst = atomicDst.string();
      m_opSymlinks.push_back(link);
    }
    else if (fs::is_directory(src, ec))
    {
      if (!collectDirPlan(src.string(), atomicDst.string()))
      {
        return false;
      }
    }
    else if (fs::is_regular_file(src, ec))
    {
      std::uintmax_t sz = fs::file_size(src, ec);
      if (ec)
      {
        ec.clear();
        sz = 0;
      }
      FileOpFile f;
      f.src = src.string();
      f.dst = atomicDst.string();
      f.size = static_cast<unsigned long long>(sz);
      m_opFiles.push_back(f);
      m_opTotalBytes += f.size;
    }
    ec.clear();
  }
  return true;
}

void FileManager::addHistoryEntry(const std::string& action,
                                  const std::string& srcDir,
                                  const std::string& dstDir,
                                  const std::vector<std::string>& names,
                                  bool success)
{
  for (size_t i = 0; i < names.size(); i++)
  {
    FileOpHistoryEntry e;
    e.action = action;
    e.srcDir = srcDir;
    e.dstDir = dstDir;
    e.name = names[i];
    e.timestamp = currentIsoDateTime();
    e.success = success;
    m_history.push_back(e);
  }
  if (!saveHistory())
  {
    return;
  }
}

const std::vector<FileOpHistoryEntry>& FileManager::history() const
{
  return m_history;
}

[[nodiscard]] bool FileManager::loadHistory()
{
  m_history.clear();
  std::string path = historyFilePathForFileManager();
  std::error_code ec;
  std::filesystem::create_directories(
    std::filesystem::path(path).parent_path(), ec);
  std::ifstream in(path);
  if (!in)
  {
    return false;
  }
  std::string line;
  while (std::getline(in, line))
  {
    if (line.empty())
    {
      continue;
    }
    size_t first = line.find('|');
    size_t second = line.find('|', first + 1);
    size_t third = line.find('|', second + 1);
    size_t fourth = line.find('|', third + 1);
    size_t fifth = line.find('|', fourth + 1);
    if (first == std::string::npos || second == std::string::npos ||
        third == std::string::npos || fourth == std::string::npos ||
        fifth == std::string::npos)
    {
      continue;
    }
    FileOpHistoryEntry e;
    e.action = line.substr(0, first);
    e.srcDir = line.substr(first + 1, second - first - 1);
    e.dstDir = line.substr(second + 1, third - second - 1);
    e.name = line.substr(third + 1, fourth - third - 1);
    e.timestamp = line.substr(fourth + 1, fifth - fourth - 1);
    e.success = (line.substr(fifth + 1) == "1");
    m_history.push_back(e);
  }
  return true;
}

bool FileManager::saveHistory() const
{
  std::string path = historyFilePathForFileManager();
  std::error_code ec;
  std::filesystem::create_directories(
    std::filesystem::path(path).parent_path(), ec);
  std::ofstream out(path);
  if (!out)
  {
    return false;
  }
  for (size_t i = 0; i < m_history.size(); i++)
  {
    const FileOpHistoryEntry& e = m_history[i];
    out << e.action << '|' << e.srcDir << '|' << e.dstDir << '|' << e.name << '|'
        << e.timestamp << '|' << (e.success ? "1" : "0") << '\n';
  }
  return out.good();
}

bool FileManager::startPaste()
{
  if (m_clipboardMode == ClipboardMode::None || m_clipboardNames.empty())
  {
    return false;
  }
  if (m_opProgress.active)
  {
    return false;
  }

  const bool isMove = (m_clipboardMode == ClipboardMode::Cut);
  if (isMove && m_clipboardSource == m_currentPath)
  {
    return false;
  }

  clearFileOp();

  const std::string srcDir = m_clipboardSource;
  const std::string dstDir = m_currentPath;

  m_opSrcDir = srcDir;
  m_opDstDir = dstDir;
  m_opTopNames = m_clipboardNames;
  m_opBuffer.resize(64 * 1024);
  m_opProgress.src = srcDir;
  m_opProgress.dst = dstDir;

  if (isMove && sameDevice(srcDir, dstDir))
  {
    m_opKind = FileOpKind::Move;
    m_opStage = FileOpStage::RenameTopLevel;
    m_opTotalBytes = 1;
  }
  else
  {
    m_opKind = isMove ? FileOpKind::Move : FileOpKind::Copy;
    m_opStage = FileOpStage::MakeDirs;
    if (!buildFileOpPlan(srcDir, dstDir, m_clipboardNames, isMove))
    {
      clearFileOp();
      return false;
    }
  }

  m_opLabel = std::string(isMove ? "Moving " : "Copying ") +
              std::to_string(m_clipboardNames.size()) +
              (m_clipboardNames.size() == 1 ? " item" : " items");

  m_opProgress.active = true;
  m_opProgress.failed = false;
  m_opProgress.label = m_opLabel;
  m_opProgress.totalBytes = m_opTotalBytes;
  m_opProgress.doneBytes = 0;
  return true;
}

bool FileManager::startDropCopy(const std::vector<std::string>& srcPaths,
                                const std::string& dstDir)
{
  if (srcPaths.empty())
  {
    return false;
  }
  if (m_opProgress.active)
  {
    return false;
  }
  std::error_code ec;
  if (!fs::is_directory(dstDir, ec))
  {
    return false;
  }

  clearFileOp();
  m_opDstDir = dstDir;
  m_opSrcDir = fs::path(srcPaths[0]).parent_path().string();
  m_opBuffer.resize(64 * 1024);
  m_opKind = FileOpKind::Copy;
  m_opStage = FileOpStage::MakeDirs;
  m_opProgress.src = m_opSrcDir;
  m_opProgress.dst = m_opDstDir;

  size_t added = 0;
  for (size_t i = 0; i < srcPaths.size(); i++)
  {
    fs::path src(srcPaths[i]);
    const fs::file_status lst = fs::symlink_status(src, ec);
    if (ec || lst.type() == fs::file_type::not_found)
    {
      return false;
    }
    const bool srcIsLink = fs::is_symlink(lst);

    const std::string baseName = src.filename().string();
    if (baseName.empty())
    {
      return false;
    }
    const std::string dstName = uniqueNameIn(dstDir, baseName);
    if (dstName.empty())
    {
      return false;
    }
    const fs::path dst = fs::path(dstDir) / atomicTempName(dstName);
    m_opTopNames.push_back(dstName);

    const std::string srcStr = src.string();
    const std::string dstStr = dst.string();
    if (dstStr.size() > srcStr.size() &&
        dstStr.compare(0, srcStr.size(), srcStr) == 0 &&
        dstStr[srcStr.size()] == '/')
    {
      return false;
    }

    if (srcIsLink)
    {
      FileOpSymlink link;
      link.src = srcStr;
      link.dst = dstStr;
      m_opSymlinks.push_back(link);
      added++;
    }
    else if (fs::is_directory(src, ec))
    {
      if (!collectDirPlan(srcStr, dstStr))
      {
        return false;
      }
      added++;
    }
    else if (fs::is_regular_file(src, ec))
    {
      std::uintmax_t sz = fs::file_size(src, ec);
      if (ec)
      {
        ec.clear();
        sz = 0;
      }
      FileOpFile f;
      f.src = srcStr;
      f.dst = dstStr;
      f.size = static_cast<unsigned long long>(sz);
      m_opFiles.push_back(f);
      m_opTotalBytes += f.size;
      added++;
    }
    ec.clear();
  }

  if (added == 0)
  {
    return false;
  }

  m_opLabel = "Copying " + std::to_string(added) +
              (added == 1 ? " item" : " items");
  m_opProgress.active = true;
  m_opProgress.failed = false;
  m_opProgress.label = m_opLabel;
  m_opProgress.totalBytes = m_opTotalBytes;
  m_opProgress.doneBytes = 0;
  return true;
}

bool FileManager::startDropMove(const std::vector<std::string>& srcPaths, const std::string& dstDir)
{
  if (srcPaths.empty())
  {
    return false;
  }
  if (m_opProgress.active)
  {
    return false;
  }
  std::error_code ec;
  if (!fs::is_directory(dstDir, ec))
  {
    return false;
  }

  clearFileOp();
  m_opDstDir = dstDir;
  m_opBuffer.resize(64 * 1024);
  m_opKind = FileOpKind::Move;
  m_opStage = FileOpStage::MakeDirs;
  m_opSrcDir = fs::path(srcPaths[0]).parent_path().string();
  m_opProgress.src = m_opSrcDir;
  m_opProgress.dst = m_opDstDir;

  size_t added = 0;
  for (size_t i = 0; i < srcPaths.size(); i++)
  {
    fs::path src(srcPaths[i]);
    const fs::file_status lst = fs::symlink_status(src, ec);
    if (ec || lst.type() == fs::file_type::not_found)
    {
      return false;
    }
    const bool srcIsLink = fs::is_symlink(lst);

    const std::string baseName = src.filename().string();
    if (baseName.empty())
    {
      return false;
    }
    
    const std::string srcStr = src.string();
    const std::string dstStr = (fs::path(dstDir) / atomicTempName(baseName)).string();
    
    if (dstStr.size() > srcStr.size() &&
        dstStr.compare(0, srcStr.size(), srcStr) == 0 &&
        dstStr[srcStr.size()] == '/')
    {
      return false; // Cannot move a directory into itself
    }

    m_opTopNames.push_back(baseName);

    if (srcIsLink)
    {
      FileOpSymlink link;
      link.src = srcStr;
      link.dst = dstStr;
      m_opSymlinks.push_back(link);
    }
    else if (fs::is_directory(src, ec))
    {
      if (!collectDirPlan(srcStr, dstStr))
      {
        return false;
      }
    }
    else if (fs::is_regular_file(src, ec))
    {
      std::uintmax_t sz = fs::file_size(src, ec);
      if (ec)
      {
        ec.clear();
        sz = 0;
      }
      FileOpFile f;
      f.src = srcStr;
      f.dst = dstStr;
      f.size = static_cast<unsigned long long>(sz);
      m_opFiles.push_back(f);
      m_opTotalBytes += f.size;
    }
    ec.clear();
    added++;
  }

  if (added == 0)
  {
    return false;
  }

  m_opLabel = "Moving " + std::to_string(added) + (added == 1 ? " item" : " items");
  m_opProgress.active = true;
  m_opProgress.failed = false;
  m_opProgress.label = m_opLabel;
  m_opProgress.totalBytes = m_opTotalBytes;
  m_opProgress.doneBytes = 0;
  return true;
}

bool FileManager::stepCopyChunk()
{
  if (m_opCancelled)
  {
    closeFileOpFds();
    return true;
  }

  if (m_opSrcFd < 0)
  {
    if (m_opFileIndex >= m_opFiles.size())
    {
      return true;
    }
    const FileOpFile& f = m_opFiles[m_opFileIndex];
    int sfd = ::open(f.src.c_str(), O_RDONLY);
    if (sfd < 0)
    {
      return false;
    }
    int dfd = ::open(f.dst.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (dfd < 0)
    {
      ::close(sfd);
      return false;
    }
    trackCreatedEntry(f.dst);
    m_opSrcFd = sfd;
    m_opDstFd = dfd;
  }

  ssize_t got = ::read(m_opSrcFd, m_opBuffer.data(), m_opBuffer.size());
  if (got < 0)
  {
    closeFileOpFds();
    return false;
  }
  if (got == 0)
  {
    closeFileOpFds();
    m_opFileIndex++;
    return true;
  }

  ssize_t sent = 0;
  while (sent < got)
  {
    ssize_t w = ::write(m_opDstFd,
                        m_opBuffer.data() + sent,
                        static_cast<size_t>(got - sent));
    if (w < 0)
    {
      if (errno == EINTR)
      {
        continue;
      }
      closeFileOpFds();
      return false;
    }
    sent += w;
  }
  m_opDoneBytes += static_cast<unsigned long long>(got);
  return true;
}

bool FileManager::stepFileOp(double budgetSeconds)
{
  const double startTime = monotonicSeconds();
  while (true)
  {
    if (m_opCancelled)
    {
      return true;
    }
    if (monotonicSeconds() - startTime >= budgetSeconds)
    {
      return false;
    }

    switch (m_opStage)
    {
      case FileOpStage::None:
        return true;

      case FileOpStage::MakeDirs:
      {
        if (m_opDirIndex >= m_opDirs.size())
        {
          m_opStage = FileOpStage::CopyFiles;
          break;
        }
        std::error_code ec;
        fs::create_directories(m_opDirs[m_opDirIndex], ec);
        if (ec)
        {
          m_opFailed = true;
          return true;
        }
        trackCreatedEntry(m_opDirs[m_opDirIndex]);
        m_opDirIndex++;
        break;
      }

      case FileOpStage::CopyFiles:
      {
        if (m_opSrcFd < 0 && m_opFileIndex >= m_opFiles.size())
        {
          m_opDoneBytes = m_opTotalBytes;
          if (!m_opSymlinks.empty())
          {
            m_opStage = FileOpStage::CopySymlinks;
          }
          else
          {
            m_opStage = FileOpStage::CommitAtomic;
          }
          break;
        }
        if (!stepCopyChunk())
        {
          m_opFailed = true;
          return true;
        }
        break;
      }

      case FileOpStage::CopySymlinks:
      {
        if (m_opSymlinkIndex >= m_opSymlinks.size())
        {
          m_opStage = FileOpStage::CommitAtomic;
          break;
        }
        const FileOpSymlink& link = m_opSymlinks[m_opSymlinkIndex];
        std::error_code localEc;
        fs::copy_symlink(fs::path(link.src), fs::path(link.dst), localEc);
        if (localEc)
        {
          m_opFailed = true;
          return true;
        }
        trackCreatedEntry(link.dst);
        m_opSymlinkIndex++;
        break;
      }

      case FileOpStage::CommitAtomic:
      {
        if (m_opCancelled)
        {
          m_opFailed = true;
          return true;
        }
        if (!commitAtomic())
        {
          m_opFailed = true;
          return true;
        }
        if (m_opKind == FileOpKind::Move)
        {
          m_opStage = FileOpStage::DeleteSources;
        }
        else
        {
          m_opStage = FileOpStage::None;
        }
        break;
      }

      case FileOpStage::DeleteSources:
      {
        if (m_opCancelled)
        {
          m_opFailed = true;
          return true;
        }
        if (m_opDeleteIndex >= m_opTopNames.size())
        {
          m_opStage = FileOpStage::None;
          break;
        }
        std::error_code ec;
        fs::path src = fs::path(m_opSrcDir) / m_opTopNames[m_opDeleteIndex];
        fs::remove_all(src, ec);
        if (ec)
        {
          m_opFailed = true;
          return true;
        }
        m_opDeleteIndex++;
        break;
      }

      case FileOpStage::RenameTopLevel:
      {
        if (m_opCancelled)
        {
          m_opFailed = true;
          return true;
        }
        if (m_opRenameIndex >= m_opTopNames.size())
        {
          m_opDoneBytes = m_opTotalBytes;
          m_opStage = FileOpStage::None;
          break;
        }
        std::error_code ec;
        fs::path src = fs::path(m_opSrcDir) / m_opTopNames[m_opRenameIndex];
        fs::path dst = fs::path(m_opDstDir) / m_opTopNames[m_opRenameIndex];
        if (fs::exists(dst, ec))
        {
          m_opFailed = true;
          return true;
        }
        fs::rename(src, dst, ec);
        if (ec)
        {
          m_opFailed = true;
          return true;
        }
        trackCreatedEntry(dst.string());
        m_opRenameIndex++;
        break;
      }
    }
  }
}

void FileManager::finalizeFileOp(bool success)
{
  closeFileOpFds();

  const FileOpKind finishedKind = m_opKind;
  const bool cancelled = m_opCancelled;

  if (!success)
  {
    rollbackCreatedEntries();
  }

  m_opProgress.active = false;
  m_opProgress.failed = !success;
  m_opProgress.cancelled = cancelled;
  m_opProgress.paused = false;
  m_opProgress.doneBytes = m_opDoneBytes;
  m_opProgress.totalBytes = m_opTotalBytes;
  m_opProgress.src = m_opSrcDir;
  m_opProgress.dst = m_opDstDir;
  m_opStage = FileOpStage::None;
  m_opKind = FileOpKind::None;
  m_opFailed = !success;
  m_opCancelled = false;
  m_opPaused = false;

  addHistoryEntry(finishedKind == FileOpKind::Move ? "Move" : "Copy",
                  m_opSrcDir,
                  m_opDstDir,
                  m_opTopNames,
                  success);

  if (success && m_clipboardMode == ClipboardMode::Cut)
  {
    m_clipboardMode = ClipboardMode::None;
    m_clipboardNames.clear();
    m_clipboardSource.clear();
  }

  loadPath(m_currentPath);
}

FileOpStatus FileManager::pollFileOp()
{
  if (!m_opProgress.active)
  {
    return FileOpStatus::Idle;
  }

  if (m_opCancelled)
  {
    finalizeFileOp(false);
    return FileOpStatus::Cancelled;
  }

  if (m_opPaused)
  {
    m_opProgress.paused = true;
    return FileOpStatus::Running;
  }

  const double kBudget = 0.008;
  const bool done = stepFileOp(kBudget);

  m_opProgress.doneBytes = m_opDoneBytes;
  m_opProgress.totalBytes = m_opTotalBytes;
  m_opProgress.src = m_opSrcDir;
  m_opProgress.dst = m_opDstDir;

  if (!done)
  {
    return FileOpStatus::Running;
  }

  const bool success = !m_opFailed;
  const FileOpKind finishedKind = m_opKind;
  finalizeFileOp(success);

  if (!success)
  {
    return FileOpStatus::Failed;
  }
  return (finishedKind == FileOpKind::Move)
    ? FileOpStatus::FinishedMove
    : FileOpStatus::FinishedCopy;
}

const FileOpProgress& FileManager::fileOpProgress() const
{
  return m_opProgress;
}

void FileManager::setFileOpPaused(bool paused)
{
  if (!m_opProgress.active)
  {
    return;
  }
  if (m_opPaused == paused)
  {
    return;
  }
  m_opPaused = paused;
  m_opProgress.paused = paused;
}

bool FileManager::fileOpPaused() const
{
  return m_opPaused;
}

ClipboardMode FileManager::clipboardMode() const
{
  return m_clipboardMode;
}

bool FileManager::refresh()
{
  return loadPath(m_currentPath);
}

void FileManager::setFilter(const std::string& filter)
{
  if (m_filter == filter)
  {
    return;
  }
  m_filter = filter;
  applyFilter();
}


const std::string& FileManager::filter() const
{
  return m_filter;
}
float FileManager::historyScrollX() const
{
  return m_historyScrollX;
}

void FileManager::setHistoryScrollX(float scrollX)
{
  if (scrollX < 0.0f)
  {
    scrollX = 0.0f;
  }
  m_historyScrollX = scrollX;
}


void FileManager::applyFilter()
{
  m_entries.clear();
  for (size_t i = 0; i < m_allEntries.size(); i++)
  {
    if (m_filter.empty() || m_allEntries[i].name.find(m_filter) != std::string::npos)
    {
      m_entries.push_back(m_allEntries[i]);
    }
  }
  sortEntries();
}

bool FileManager::goBack()
{
  if (m_backStack.empty())
  {
    return false;
  }
  std::string target = m_backStack.back();
  m_backStack.pop_back();
  std::string old = m_currentPath;
  if (!loadPath(target))
  {
    return false;
  }
  m_forwardStack.push_back(old);
  return true;
}

bool FileManager::goForward()
{
  if (m_forwardStack.empty())
  {
    return false;
  }
  std::string target = m_forwardStack.back();
  m_forwardStack.pop_back();
  std::string old = m_currentPath;
  if (!loadPath(target))
  {
    return false;
  }
  m_backStack.push_back(old);
  return true;
}

bool FileManager::goUp()
{
  std::string parent = parentOf(m_currentPath);
  if (parent.empty() || parent == m_currentPath)
  {
    return false;
  }
  return setPath(parent);
}

bool FileManager::canGoBack() const
{
  return !m_backStack.empty();
}

bool FileManager::canGoForward() const
{
  return !m_forwardStack.empty();
}

std::string FileManager::parentOf(const std::string& path)
{
  if (path.empty() || path == "/")
  {
    return "";
  }
  std::string p = path;
  while (p.size() > 1 && p.back() == '/')
  {
    p.pop_back();
  }
  size_t slash = p.find_last_of('/');
  if (slash == std::string::npos)
  {
    return "";
  }
  if (slash == 0)
  {
    return "/";
  }
  return p.substr(0, slash);
}

const std::string& FileManager::currentPath() const
{
  return m_currentPath;
}

const std::vector<Entry>& FileManager::entries() const
{
  return m_entries;
}

/**
 * @brief Formats a time_t value as "YYYY-MM-DD HH:MM".
 * @param t Time value.
 * @return Formatted string, or "-" if t is 0.
 */
static std::string formatTime(time_t t)
{
  if (t == 0)
  {
    return "-";
  }
  struct tm tmBuf;
  if (localtime_r(&t, &tmBuf) == nullptr)
  {
    return "-";
  }
  char buf[32];
  std::strftime(buf, sizeof(buf), "%Y-%m-%d %H:%M", &tmBuf);
  return std::string(buf);
}

bool FileManager::buildEntry(const std::string& fullPath, const std::string& name, Entry& out)
{
  std::error_code ec;
  const fs::file_status lst = fs::symlink_status(fullPath, ec);
  if (ec)
  {
    return false;
  }
  out.name = name;
  out.isSymlink = fs::is_symlink(lst);
  out.isBrokenLink = false;

  struct stat st;
  if (::stat(fullPath.c_str(), &st) != 0)
  {
    if (!out.isSymlink)
    {
      return false;
    }
    struct stat linkSt;
    if (::lstat(fullPath.c_str(), &linkSt) != 0)
    {
      return false;
    }
    out.isBrokenLink = true;
    out.isDirectory = false;
    out.isExecutable = false;
    out.sizeBytes = 0;
    out.sizeText = "-";
    out.typeText = "Broken link";
    out.ownerText = ownerName(linkSt.st_uid);
    out.permText = permissionsToString(static_cast<unsigned int>(linkSt.st_mode));
    return true;
  }

  out.isDirectory = S_ISDIR(st.st_mode) != 0;
  out.isExecutable = !out.isDirectory && (st.st_mode & (S_IXUSR | S_IXGRP | S_IXOTH)) != 0;
  out.ownerText = ownerName(st.st_uid);
  out.permText = permissionsToString(static_cast<unsigned int>(st.st_mode));
  out.createdTime = st.st_ctime;
  out.modifiedTime = st.st_mtime;
  out.createdText = formatTime(out.createdTime);
  out.modifiedText = formatTime(out.modifiedTime);
  if (out.isDirectory)
  {
    out.sizeText = countChildren(fullPath);
    out.typeText = "Folder";
  }
  else
  {
    out.sizeBytes = static_cast<unsigned long long>(st.st_size);
    out.sizeText = formatSize(out.sizeBytes);
    out.typeText = typeTextForName(name);
  }
  if (out.isSymlink)
  {
    out.typeText += " ->";
  }
  return true;
}

void FileManager::sortEntries()
{
  const SortField field = m_sortField;
  const bool ascending = m_sortAscending;
  std::sort(m_entries.begin(), m_entries.end(),
    [field, ascending](const Entry& a, const Entry& b)
    {
      if (a.isDirectory != b.isDirectory)
      {
        return a.isDirectory;
      }
      int cmp = 0;
      switch (field)
      {
        case SortField::Name:
        {
          if (a.name < b.name) cmp = -1;
          else if (b.name < a.name) cmp = 1;
          break;
        }
        case SortField::Size:
        {
          if (a.sizeBytes < b.sizeBytes) cmp = -1;
          else if (b.sizeBytes < a.sizeBytes) cmp = 1;
          break;
        }
        case SortField::Type:
        {
          if (a.typeText < b.typeText) cmp = -1;
          else if (b.typeText < a.typeText) cmp = 1;
          break;
        }
        case SortField::Owner:
        {
          if (a.ownerText < b.ownerText) cmp = -1;
          else if (b.ownerText < a.ownerText) cmp = 1;
          break;
        }
        case SortField::Permissions:
        {
          if (a.permText < b.permText) cmp = -1;
          else if (b.permText < a.permText) cmp = 1;
          break;
        }
        case SortField::DateCreated:
        {
          if (a.createdTime < b.createdTime) cmp = -1;
          else if (b.createdTime < a.createdTime) cmp = 1;
          break;
        }
        case SortField::DateModified:
        {
          if (a.modifiedTime < b.modifiedTime) cmp = -1;
          else if (b.modifiedTime < a.modifiedTime) cmp = 1;
          break;
        }
      }
      if (cmp == 0 && field != SortField::Name)
      {
        if (a.name < b.name) cmp = -1;
        else if (b.name < a.name) cmp = 1;
      }
      return ascending ? (cmp < 0) : (cmp > 0);
    });
}

void FileManager::setSort(SortField field, bool ascending)
{
  if (m_sortField == field && m_sortAscending == ascending)
  {
    return;
  }
  m_sortField = field;
  m_sortAscending = ascending;
  sortEntries();
}

SortField FileManager::sortField() const
{
  return m_sortField;
}

bool FileManager::sortAscending() const
{
  return m_sortAscending;
}

std::string FileManager::formatSize(unsigned long long bytes) const
{
  const char* units[] = {"B", "KB", "MB", "GB", "TB"};
  double value = static_cast<double>(bytes);
  int unit = 0;
  while (value >= 1024.0 && unit < 4)
  {
    value /= 1024.0;
    unit++;
  }
  char buf[32];
  if (unit == 0)
  {
    std::snprintf(buf, sizeof(buf), "%llu %s", bytes, units[unit]);
  }
  else
  {
    std::snprintf(buf, sizeof(buf), "%.1f %s", value, units[unit]);
  }
  return std::string(buf);
}

std::string FileManager::countChildren(const std::string& path) const
{
  std::error_code ec;
  size_t count = 0;
  for (const auto& dirEntry : fs::directory_iterator(path, ec))
  {
    (void)dirEntry;
    count++;
  }
  if (ec)
  {
    return "-";
  }
  if (count == 1)
  {
    return "1 item";
  }
  return std::to_string(count) + " items";
}

std::string FileManager::permissionsToString(unsigned int mode) const
{
  char buf[11];
  buf[0] = S_ISDIR(mode) ? 'd' : '-';
  buf[1] = (mode & S_IRUSR) ? 'r' : '-';
  buf[2] = (mode & S_IWUSR) ? 'w' : '-';
  buf[3] = (mode & S_IXUSR) ? 'x' : '-';
  buf[4] = (mode & S_IRGRP) ? 'r' : '-';
  buf[5] = (mode & S_IWGRP) ? 'w' : '-';
  buf[6] = (mode & S_IXGRP) ? 'x' : '-';
  buf[7] = (mode & S_IROTH) ? 'r' : '-';
  buf[8] = (mode & S_IWOTH) ? 'w' : '-';
  buf[9] = (mode & S_IXOTH) ? 'x' : '-';
  buf[10] = '\0';
  return std::string(buf);
}

std::string FileManager::ownerName(unsigned int uid) const
{
  struct passwd* pw = getpwuid(uid);
  if (pw == nullptr || pw->pw_name == nullptr)
  {
    return std::to_string(uid);
  }
  return std::string(pw->pw_name);
}

std::string FileManager::typeTextForName(const std::string& name) const
{
  size_t dot = name.find_last_of('.');
  if (dot == std::string::npos || dot == 0 || dot + 1 >= name.size())
  {
    return "File";
  }
  return name.substr(dot + 1) + " file";
}
