#include "Installation.h"
#include <bcrypt.h>
#include <set>
#include <algorithm>

namespace setup {
static void ValidateDataDirectory(const fs::path& directory, const fs::path& installation) {
    auto data = directory.wstring();
    auto root = fs::absolute(installation).lexically_normal().make_preferred().wstring();
    if (directory == directory.root_path() || _wcsicmp(data.c_str(), root.c_str()) == 0
        || (root.size() > data.size() && _wcsnicmp(root.c_str(), data.c_str(), data.size()) == 0 && root[data.size()] == L'\\'))
        throw std::runtime_error(Utf8(Text("Installer_UninstallDataUnsafe")));
    for (auto path = directory; path != path.root_path(); path = path.parent_path()) {
        DWORD attributes = GetFileAttributesW(path.c_str());
        if (attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_REPARSE_POINT))
            throw std::runtime_error(Utf8(Text("Installer_UninstallDataUnsafe")));
    }
}
static std::wstring DataMutexName(const fs::path& directory) {
    auto value = directory.wstring();
    int length = LCMapStringEx(LOCALE_NAME_INVARIANT, LCMAP_UPPERCASE, value.c_str(), static_cast<int>(value.size()), nullptr, 0, nullptr, nullptr, 0);
    Check(length > 0, "DataDirectoryCase");
    std::wstring upper(length, L'\0');
    Check(LCMapStringEx(LOCALE_NAME_INVARIANT, LCMAP_UPPERCASE, value.c_str(), static_cast<int>(value.size()), upper.data(), length, nullptr, nullptr, 0) == length, "DataDirectoryCase");
    auto input = Utf8(upper);
    BCRYPT_ALG_HANDLE algorithm = nullptr;
    Check(BCryptOpenAlgorithmProvider(&algorithm, BCRYPT_SHA256_ALGORITHM, nullptr, 0) == 0, "DataHashProvider");
    unsigned char digest[32]{};
    auto result = BCryptHash(algorithm, nullptr, 0, reinterpret_cast<PUCHAR>(input.data()), static_cast<ULONG>(input.size()), digest, sizeof(digest));
    BCryptCloseAlgorithmProvider(algorithm, 0);
    Check(result == 0, "DataDirectoryHash");
    std::wstring name = DataMutexPrefix;
    constexpr wchar_t digits[] = L"0123456789ABCDEF";
    for (unsigned char byte : digest) { name += digits[byte >> 4]; name += digits[byte & 15]; }
    return name;
}
struct DataLease {
    Handle mutex;
    explicit DataLease(const fs::path& directory) : mutex(CreateMutexW(nullptr, FALSE, DataMutexName(directory).c_str())) {
        Check(mutex.value != nullptr, "DataDirectoryMutex");
        DWORD result = WaitForSingleObject(mutex.value, 20000);
        Check(result == WAIT_OBJECT_0 || result == WAIT_ABANDONED, "DataDirectoryBusy");
    }
    ~DataLease() { ReleaseMutex(mutex.value); }
};
static bool DataNeedsElevation(const fs::path& directory) {
    DWORD attributes = GetFileAttributesW(directory.c_str());
    if (attributes == INVALID_FILE_ATTRIBUTES) return GetLastError() == ERROR_ACCESS_DENIED;
    if ((attributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0) return !CanWrite(directory.parent_path());
    if ((attributes & FILE_ATTRIBUTE_DIRECTORY) == 0) return !CanWrite(directory.parent_path());
    return !CanWrite(directory);
}
static void DeleteDataTree(const fs::path& directory) {
    DWORD attributes = GetFileAttributesW(directory.c_str());
    if (attributes == INVALID_FILE_ATTRIBUTES) {
        DWORD error = GetLastError();
        Check(error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND, "ReadApplicationData");
        return;
    }
    if ((attributes & FILE_ATTRIBUTE_DIRECTORY) != 0 && (attributes & FILE_ATTRIBUTE_REPARSE_POINT) == 0)
        for (const auto& entry : fs::directory_iterator(directory)) DeleteDataTree(entry.path());
    if ((attributes & FILE_ATTRIBUTE_READONLY) != 0 && (attributes & FILE_ATTRIBUTE_REPARSE_POINT) == 0)
        Check(SetFileAttributesW(directory.c_str(), attributes & ~FILE_ATTRIBUTE_READONLY) != 0, "WritableApplicationData");
    Check(((attributes & FILE_ATTRIBUTE_DIRECTORY) != 0 ? RemoveDirectoryW(directory.c_str()) : DeleteFileW(directory.c_str())) != 0, "DeleteApplicationData");
}
static void CheckDataDeletion(const fs::path& directory, std::vector<std::unique_ptr<Handle>>& handles) {
    DWORD attributes = GetFileAttributesW(directory.c_str());
    if (attributes == INVALID_FILE_ATTRIBUTES) {
        DWORD error = GetLastError();
        Check(error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND, "ReadApplicationData");
        return;
    }
    DWORD access = DELETE | FILE_READ_ATTRIBUTES;
    if ((attributes & FILE_ATTRIBUTE_READONLY) != 0 && (attributes & FILE_ATTRIBUTE_REPARSE_POINT) == 0) access |= FILE_WRITE_ATTRIBUTES;
    auto handle = std::make_unique<Handle>(CreateFileW(directory.c_str(), access, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
        nullptr, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, nullptr));
    Check(handle->value != INVALID_HANDLE_VALUE, "ApplicationDataInUse");
    handles.push_back(std::move(handle));
    if ((attributes & FILE_ATTRIBUTE_DIRECTORY) != 0 && (attributes & FILE_ATTRIBUTE_REPARSE_POINT) == 0)
        for (const auto& entry : fs::directory_iterator(directory)) CheckDataDeletion(entry.path(), handles);
}
bool UninstallDataNeedsElevation(const Options& options) {
    return DataNeedsElevation(UninstallDataDirectory(options));
}
void CompleteUninstallData(const Options& options) {
    auto data = UninstallDataDirectory(options);
    ValidateDataDirectory(data, options.root);
    DataLease lease(data);
    std::vector<std::unique_ptr<Handle>> handles;
    CheckDataDeletion(data, handles);
    handles.clear();
    DeleteDataTree(data);
}
static std::array<unsigned char, 32> Hash(const fs::path& path) {
    Handle input(CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, nullptr));
    Check(input.value != INVALID_HANDLE_VALUE, "OpenUninstaller");
    return Sha256(input.value);
}
bool PrepareUninstallWorker(const Options& options) {
    auto record = Find(options.root, options.owner);
    if (!record && !HasPendingTransaction(options)) throw std::runtime_error("INSTALL_REGISTRATION_MISMATCH");
    auto installed = Owned(options.root, UninstallerName);
    bool atInstalledPath = _wcsicmp(Self().c_str(), installed.c_str()) == 0;
    if (options.worker) {
        if (atInstalledPath) throw std::runtime_error("UNINSTALL_WORKER_MUST_BE_TEMPORARY");
        if (options.parent) {
            Handle parent(OpenProcess(SYNCHRONIZE | PROCESS_QUERY_LIMITED_INFORMATION, FALSE, options.parent));
            if (parent.value != nullptr) {
                if (WaitForSingleObject(parent.value, 0) == WAIT_TIMEOUT) {
                    wchar_t path[32768]{};
                    DWORD count = 32768;
                    if (QueryFullProcessImageNameW(parent.value, 0, path, &count))
                        Check(_wcsicmp(path, installed.c_str()) == 0, "UninstallParentIdentity");
                    else
                        Check(WaitForSingleObject(parent.value, 0) == WAIT_OBJECT_0, "UninstallParentIdentity");
                }
                Check(WaitForSingleObject(parent.value, 15000) == WAIT_OBJECT_0, "UninstallParentExit");
            }
        }
        if (Hash(installed) != Hash(Self())) throw std::runtime_error("UNINSTALLER_IDENTITY_MISMATCH");
        return true;
    }
    if (!atInstalledPath) throw std::runtime_error("UNINSTALLER_LOCATION_MISMATCH");
    auto folder = TemporaryDirectory() / L"uninstall" / Guid();
    fs::create_directories(folder);
    auto worker = folder / UninstallerName;
    Check(CopyFileW(installed.c_str(), worker.c_str(), TRUE) != 0, "CopyUninstallWorker");
    auto parameters = L"--worker --directory " + Quote(options.root) + L" --owner-sid " + Quote(options.owner) + L" --parent " + std::to_wstring(GetCurrentProcessId())
        + (options.keepData ? L" --keep-data" : L" --remove-data") + (options.quiet ? L" --quiet" : L"");
    Run(worker.wstring(), parameters, false, false);
    Log(L"Uninstall handed off to temporary worker");
    return false;
}
void Uninstall(const Options& requested) {
    Options options = requested;
    options.root = ValidateRoot(options.root);
    auto root = fs::path(options.root);
    CheckCancelled(options);
    auto data = UninstallDataDirectory(options);
    if (!options.keepData) ValidateDataDirectory(data, root);
    if ((MachineInstall && !IsUserAnAdmin()) || !CanWrite(root) || (!options.keepData && DataNeedsElevation(data))) {
        if (options.stage || IsUserAnAdmin()) throw std::runtime_error(Utf8(Text("Installer_DirectoryNotWritable")));
        auto arguments = L"--worker --quiet --directory " + Quote(options.root) + L" --owner-sid " + Quote(options.owner);
        arguments += options.keepData ? L" --keep-data" : L" --remove-data";
        if (!options.cancelFile.empty()) arguments += L" --cancel-file " + Quote(options.cancelFile);
        auto result = Run(Self(), arguments, true);
        if (result != 0) { CheckCancelled(options); throw std::runtime_error(Utf8(Text("Installer_Failed"))); }
        return;
    }
    ProductLease owner(options.owner);
    std::set<fs::path> directories;
    {
        DirectoryLease lease(root);
        CloseApplication(options.root);
        if (RecoverTransactions(options)) return;
        if (fs::exists(Owned(root, L"._update_backup"))) throw std::runtime_error("INSTALL_RECOVERY_REQUIRED");
        auto record = Find(options.root, options.owner);
        if (!record) throw std::runtime_error("INSTALL_REGISTRATION_MISMATCH");
        if (Hash(Owned(root, UninstallerName)) != Hash(Self())) throw std::runtime_error("UNINSTALLER_IDENTITY_MISMATCH");
        auto files = ReadLines(Owned(root, Manifest));
        for (const auto& name : files) {
            auto path = Owned(root, name);
            auto top = fs::path(name).begin()->wstring();
            if (top.starts_with(L"._") || _wcsicmp(top.c_str(), UninstallerName) == 0)
                throw std::runtime_error("UNINSTALL_INVALID_MANIFEST");
            for (auto directory = path.parent_path(); directory != root; directory = directory.parent_path()) directories.insert(directory);
        }
        files.push_back(Manifest);
        auto executable = (root / MainExecutable).wstring();
        auto locations = InstallShortcuts(options);
        std::vector<std::wstring> shortcuts;
        for (const auto& [registered, expected] : {std::pair{record.desktop, locations.desktop}, std::pair{record.menu, locations.menu}}) {
            if (!registered.empty() && _wcsicmp(registered.c_str(), expected.c_str()) == 0 && ShortcutTargets(registered, executable))
                shortcuts.push_back(registered);
        }
        Log(L"Uninstall start root=" + options.root + L" id=" + record.id);
        std::unique_ptr<DataLease> dataLease;
        if (!options.keepData) {
            dataLease = std::make_unique<DataLease>(data);
            std::vector<std::unique_ptr<Handle>> handles;
            CheckDataDeletion(data, handles);
        }
        ApplyTransaction(options, record, record, files, shortcuts, true, [&] {
            for (const auto& name : files) {
                CheckCancelled(options);
                auto path = Owned(root, name);
                if (fs::is_regular_file(path)) fs::remove(path);
            }
            for (const auto& shortcut : shortcuts) {
                CheckCancelled(options);
                if (ShortcutTargets(shortcut, executable))
                    Check(DeleteFileW(shortcut.c_str()) != 0, "DeleteShortcut");
            }
            if (options.checkpoint) options.checkpoint("uninstall-files-staged");
            CheckCancelled(options);
            RemoveRegistration(record);
            if (options.checkpoint) options.checkpoint("uninstall-registration-removed");
        });
    }
    std::vector<fs::path> sorted(directories.begin(), directories.end());
    std::sort(sorted.begin(), sorted.end(), [](const auto& a, const auto& b) { return a.wstring().size() > b.wstring().size(); });
    for (const auto& directory : sorted) if (fs::is_directory(directory) && fs::is_empty(directory)) fs::remove(directory);
    if (fs::is_empty(root)) fs::remove(root);
    Log(options.keepData ? L"Uninstall complete; data retained" : L"Uninstall complete; data removed");
}
}
