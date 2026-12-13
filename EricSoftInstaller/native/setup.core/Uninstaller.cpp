#include "Installation.h"
#include <bcrypt.h>
#include <restartmanager.h>
#include <tlhelp32.h>
#include <set>
#include <algorithm>

namespace setup {
static bool SharingConflict(DWORD error) {
    return error == ERROR_SHARING_VIOLATION || error == ERROR_LOCK_VIOLATION;
}
static void KillUninstallProcess(DWORD pid, HANDLE process) {
    BOOL critical = FALSE;
    if (pid == GetCurrentProcessId() || WaitForSingleObject(process, 0) != WAIT_TIMEOUT ||
        !IsProcessCritical(process, &critical) || critical) return;
    WCHAR system[MAX_PATH]{};
    UINT length = GetSystemDirectoryW(system, MAX_PATH);
    Check(length != 0 && length < MAX_PATH, "GetSystemDirectory");
    auto taskkill = fs::path(system) / L"taskkill.exe";
    Log(L"Uninstall terminating process PID " + std::to_wstring(pid));
    Run(taskkill.wstring(), L"/F /PID " + std::to_wstring(pid), false);
    if (WaitForSingleObject(process, 10000) != WAIT_OBJECT_0)
        throw std::runtime_error(Utf8(Text("Installer_CloseApplication")));
}
void StopUninstallProcesses(const std::wstring& root) {
    auto directory = fs::path(root).lexically_normal().make_preferred().wstring();
    if (directory.empty()) return;
    if (directory.back() != L'\\') directory += L'\\';
    Handle snapshot(CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0));
    Check(snapshot.value != INVALID_HANDLE_VALUE, "UninstallProcessSnapshot");
    PROCESSENTRY32W entry{sizeof(entry)};
    for (BOOL more = Process32FirstW(snapshot.value, &entry); more; more = Process32NextW(snapshot.value, &entry)) {
        if (entry.th32ProcessID == GetCurrentProcessId()) continue;
        Handle process(OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION | SYNCHRONIZE, FALSE, entry.th32ProcessID));
        if (!process.value) continue;
        std::wstring image(32768, L'\0');
        DWORD size = static_cast<DWORD>(image.size());
        if (!QueryFullProcessImageNameW(process.value, 0, image.data(), &size)) continue;
        image.resize(size);
        if (_wcsnicmp(image.c_str(), directory.c_str(), directory.size()) == 0)
            KillUninstallProcess(entry.th32ProcessID, process.value);
    }
}
struct RestartManagerSession {
    DWORD id = 0;
    RestartManagerSession() {
        WCHAR key[CCH_RM_SESSION_KEY + 1]{};
        auto status = RmStartSession(&id, 0, key);
        SetLastError(status);
        Check(status == ERROR_SUCCESS, "StartUninstallLockSession");
    }
    ~RestartManagerSession() { RmEndSession(id); }
};
static void KillFileOwners(const std::vector<fs::path>& files) {
    if (files.empty()) return;
    RestartManagerSession session;
    std::vector<LPCWSTR> paths;
    for (const auto& file : files) paths.push_back(file.c_str());
    auto status = RmRegisterResources(session.id, static_cast<UINT>(paths.size()), paths.data(), 0, nullptr, 0, nullptr);
    SetLastError(status);
    Check(status == ERROR_SUCCESS, "RegisterUninstallLockedFiles");
    std::vector<RM_PROCESS_INFO> owners;
    for (int attempt = 0; attempt < 4; ++attempt) {
        UINT count = static_cast<UINT>(owners.size()), needed = 0;
        DWORD reboot = 0;
        status = RmGetList(session.id, &needed, &count, owners.empty() ? nullptr : owners.data(), &reboot);
        if (status == ERROR_SUCCESS) {
            owners.resize(count);
            break;
        }
        SetLastError(status);
        Check(status == ERROR_MORE_DATA, "ListUninstallFileOwners");
        owners.resize(needed);
    }
    SetLastError(status);
    Check(status == ERROR_SUCCESS, "ResolveUninstallFileOwners");
    for (const auto& owner : owners) {
        if (owner.ApplicationType == RmCritical || owner.ApplicationType == RmService) continue;
        auto pid = owner.Process.dwProcessId;
        Handle process(OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION | SYNCHRONIZE, FALSE, pid));
        if (!process.value) continue;
        FILETIME created{}, exit{}, kernel{}, user{};
        if (GetProcessTimes(process.value, &created, &exit, &kernel, &user) &&
            CompareFileTime(&created, &owner.Process.ProcessStartTime) == 0)
            KillUninstallProcess(pid, process.value);
    }
}
static void UnlockUninstallFiles(const std::vector<fs::path>& files) {
    std::vector<fs::path> locked;
    for (const auto& file : files) {
        Handle probe(CreateFileW(file.c_str(), GENERIC_READ | DELETE, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
            nullptr, OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT, nullptr));
        if (probe.value == INVALID_HANDLE_VALUE && SharingConflict(GetLastError())) locked.push_back(file);
    }
    KillFileOwners(locked);
}
static void RemoveUninstallFile(const fs::path& file) {
    std::error_code error;
    fs::remove(file, error);
    if (error && SharingConflict(static_cast<DWORD>(error.value()))) {
        KillFileOwners({file});
        fs::remove(file, error);
    }
    if (error) throw fs::filesystem_error("DeleteInstalledFile", file, error);
}
static void ValidateDataPath(const fs::path& directory, const fs::path& installation, DataKind kind) {
    auto data = directory.wstring();
    auto root = fs::absolute(installation).lexically_normal().make_preferred().wstring();
    if (!directory.is_absolute() || directory == directory.root_path() || _wcsicmp(data.c_str(), root.c_str()) == 0
        || (root.size() > data.size() && _wcsnicmp(root.c_str(), data.c_str(), data.size()) == 0 && root[data.size()] == L'\\'))
        throw std::runtime_error(Utf8(Text("Installer_UninstallDataUnsafe")));
    for (auto path = directory; path != path.root_path(); path = path.parent_path()) {
        DWORD attributes = GetFileAttributesW(path.c_str());
        if (attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_REPARSE_POINT))
            throw std::runtime_error(Utf8(Text("Installer_UninstallDataUnsafe")));
    }
    DWORD attributes = GetFileAttributesW(directory.c_str());
    if (attributes != INVALID_FILE_ATTRIBUTES && ((attributes & FILE_ATTRIBUTE_DIRECTORY) != 0) != (kind == DataKind::Directory))
        throw std::runtime_error(Utf8(Text("Installer_UninstallDataUnsafe")));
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
static bool FileDataNeedsElevation(const fs::path& directory) {
    DWORD attributes = GetFileAttributesW(directory.c_str());
    if (attributes == INVALID_FILE_ATTRIBUTES) return GetLastError() == ERROR_ACCESS_DENIED;
    if ((attributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0) return !CanWrite(directory.parent_path());
    if ((attributes & FILE_ATTRIBUTE_DIRECTORY) == 0) return !CanWrite(directory.parent_path());
    return !CanWrite(directory);
}
static void DeleteDataTree(const fs::path& directory, bool recursive = true) {
    DWORD attributes = GetFileAttributesW(directory.c_str());
    if (attributes == INVALID_FILE_ATTRIBUTES) {
        DWORD error = GetLastError();
        Check(error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND, "ReadApplicationData");
        return;
    }
    if ((attributes & FILE_ATTRIBUTE_DIRECTORY) != 0) {
        Check(recursive, "ApplicationDataFileExpected");
        if ((attributes & FILE_ATTRIBUTE_REPARSE_POINT) == 0)
            for (const auto& entry : fs::directory_iterator(directory)) DeleteDataTree(entry.path());
    }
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
    if (handle->value == INVALID_HANDLE_VALUE && SharingConflict(GetLastError()) &&
        (attributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)) == 0) {
        KillFileOwners({directory});
        handle->value = CreateFileW(directory.c_str(), access, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
            nullptr, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    }
    Check(handle->value != INVALID_HANDLE_VALUE, "ApplicationDataInUse");
    handles.push_back(std::move(handle));
    if ((attributes & FILE_ATTRIBUTE_DIRECTORY) != 0 && (attributes & FILE_ATTRIBUTE_REPARSE_POINT) == 0)
        for (const auto& entry : fs::directory_iterator(directory)) CheckDataDeletion(entry.path(), handles);
}
static bool MissingData(LSTATUS status) {
    return status == ERROR_FILE_NOT_FOUND || status == ERROR_PATH_NOT_FOUND;
}
static LSTATUS OpenRegistryData(const Options& options, const DataTarget& target, Key& key, HKEY& hive, std::wstring& path) {
    hive = target.hive;
    path = hive == HKEY_CURRENT_USER ? UserPath(options.owner, target.path.c_str(), hive) : target.path;
    for (size_t end = 0; end != std::wstring::npos;) {
        end = path.find(L'\\', end + 1);
        Key component;
        auto status = RegOpenKeyExW(hive, path.substr(0, end).c_str(), REG_OPTION_OPEN_LINK,
            KEY_QUERY_VALUE | target.view, &component.value);
        if (status != ERROR_SUCCESS) return status;
        DWORD type = 0;
        status = RegQueryValueExW(component.value, L"SymbolicLinkValue", nullptr, &type, nullptr, nullptr);
        if (status == ERROR_SUCCESS && type == REG_LINK) return ERROR_INVALID_DATA;
        if (status != ERROR_SUCCESS && !MissingData(status)) return status;
    }
    REGSAM access = KEY_SET_VALUE;
    if (!target.value) access |= DELETE | KEY_ENUMERATE_SUB_KEYS | KEY_QUERY_VALUE;
    return RegOpenKeyExW(hive, path.c_str(), REG_OPTION_OPEN_LINK, access | target.view, &key.value);
}
static bool RegistryDataNeedsElevation(const Options& options, const DataTarget& target) {
    Key key;
    HKEY hive;
    std::wstring path;
    auto status = OpenRegistryData(options, target, key, hive, path);
    if (status == ERROR_ACCESS_DENIED) return true;
    Check(status == ERROR_SUCCESS || MissingData(status), "OpenApplicationRegistryData");
    return false;
}
static void DeleteRegistryData(const Options& options, const DataTarget& target) {
    HKEY hive;
    std::wstring path;
    {
        Key key;
        auto opened = OpenRegistryData(options, target, key, hive, path);
        if (MissingData(opened)) return;
        Check(opened == ERROR_SUCCESS, "OpenApplicationRegistryData");
        auto deleted = target.value ? RegDeleteValueW(key.value, target.value->c_str()) : RegDeleteTreeW(key.value, nullptr);
        Check(deleted == ERROR_SUCCESS || MissingData(deleted), "DeleteApplicationRegistryData");
        if (target.value) return;
    }
    auto deleted = RegDeleteKeyExW(hive, path.c_str(), target.view, 0);
    Check(deleted == ERROR_SUCCESS || MissingData(deleted), "DeleteApplicationRegistryKey");
}
static std::wstring DataDisplayPath(const DataTarget& target) {
    if (target.kind != DataKind::Registry) return target.path;
    return std::wstring(target.hive == HKEY_CURRENT_USER ? L"HKCU\\" : L"HKLM\\") + target.path;
}
std::vector<std::wstring> UninstallDataPlan(const Options& options) {
    std::vector<std::wstring> plan;
    for (const auto& target : UninstallDataTargets(options)) {
        std::wstring kind = target.kind == DataKind::Directory ? L"D" : target.kind == DataKind::File ? L"F" : L"R";
        plan.push_back(kind + L"\t" + DataDisplayPath(target) + L"\t" + std::to_wstring(target.view) +
            (target.value ? L"\t" + *target.value : L""));
    }
    return plan;
}
std::wstring UninstallDataSummary(const Options& options) {
    std::wstring summary;
    for (const auto& target : UninstallDataTargets(options)) {
        if (!summary.empty()) summary += L"\r\n";
        summary += DataDisplayPath(target);
        if (target.value) summary += L" [" + *target.value + L"]";
    }
    return summary;
}
bool UninstallDataNeedsElevation(const Options& options) {
    bool needsElevation = false;
    for (const auto& target : UninstallDataTargets(options)) {
        if (target.kind == DataKind::Registry) {
            if (RegistryDataNeedsElevation(options, target)) needsElevation = true;
        } else {
            ValidateDataPath(target.path, options.root, target.kind);
            if (FileDataNeedsElevation(target.path)) needsElevation = true;
        }
    }
    return needsElevation;
}
static std::vector<std::unique_ptr<DataLease>> LockData(const Options& options, const std::vector<DataTarget>& targets) {
    auto less = [](const std::wstring& a, const std::wstring& b) { return _wcsicmp(a.c_str(), b.c_str()) < 0; };
    std::set<std::wstring, decltype(less)> paths;
    for (const auto& target : targets) {
        if (target.kind == DataKind::Registry) continue;
        ValidateDataPath(target.path, options.root, target.kind);
        paths.insert(target.path);
    }
    std::vector<std::unique_ptr<DataLease>> leases;
    for (const auto& path : paths) leases.push_back(std::make_unique<DataLease>(path));
    return leases;
}
static void CheckUninstallData(const Options& options, const std::vector<DataTarget>& targets) {
    std::vector<std::unique_ptr<Handle>> handles;
    for (const auto& target : targets) {
        if (target.kind == DataKind::Registry) Check(!RegistryDataNeedsElevation(options, target), "ApplicationRegistryDataAccess");
        else {
            ValidateDataPath(target.path, options.root, target.kind);
            CheckDataDeletion(target.path, handles);
        }
    }
}
void CompleteUninstallData(const Options& options) {
    auto targets = UninstallDataTargets(options);
    auto leases = LockData(options, targets);
    CheckUninstallData(options, targets);
    for (const auto& target : targets) {
        if (target.kind == DataKind::Registry) DeleteRegistryData(options, target);
        else {
            ValidateDataPath(target.path, options.root, target.kind);
            DeleteDataTree(target.path, target.kind == DataKind::Directory);
        }
    }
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
    if ((MachineInstall && !IsUserAnAdmin()) || !CanWrite(root) || (!options.keepData && UninstallDataNeedsElevation(options))) {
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
        if (RecoverTransactions(options)) return;
        if (fs::exists(Owned(root, L"._update_backup"))) throw std::runtime_error("INSTALL_RECOVERY_REQUIRED");
        auto record = Find(options.root, options.owner);
        if (!record) throw std::runtime_error("INSTALL_REGISTRATION_MISMATCH");
        if (Hash(Owned(root, UninstallerName)) != Hash(Self())) throw std::runtime_error("UNINSTALLER_IDENTITY_MISMATCH");
        StopUninstallProcesses(options.root);
        auto manifest = Owned(root, Manifest);
        UnlockUninstallFiles({manifest});
        auto files = ReadLines(manifest);
        std::vector<fs::path> installedPaths{manifest, Owned(root, UninstallerName)};
        for (const auto& name : files) {
            auto path = Owned(root, name);
            auto top = fs::path(name).begin()->wstring();
            if (top.starts_with(L"._") || _wcsicmp(top.c_str(), UninstallerName) == 0)
                throw std::runtime_error("UNINSTALL_INVALID_MANIFEST");
            installedPaths.push_back(path);
            for (auto directory = path.parent_path(); directory != root; directory = directory.parent_path()) directories.insert(directory);
        }
        files.push_back(Manifest);
        auto executable = (root / MainExecutable).wstring();
        auto locations = InstallShortcuts(options);
        auto operation = record;
        operation.startup.clear();
        std::vector<std::wstring> shortcuts;
        for (const auto& [registered, expected] : {std::pair{record.desktop, locations.desktop}, std::pair{record.menu, locations.menu}}) {
            if (!registered.empty() && _wcsicmp(registered.c_str(), expected.c_str()) == 0 && ShortcutTargets(registered, executable))
                shortcuts.push_back(registered);
        }
        Log(L"Uninstall start root=" + options.root + L" id=" + record.id);
        std::vector<std::unique_ptr<DataLease>> dataLeases;
        if (!options.keepData) {
            auto targets = UninstallDataTargets(options);
            dataLeases = LockData(options, targets);
            CheckUninstallData(options, targets);
        }
        UnlockUninstallFiles(installedPaths);
        ApplyTransaction(options, record, operation, files, shortcuts, true, [&] {
            for (const auto& name : files) {
                CheckCancelled(options);
                auto path = Owned(root, name);
                if (fs::is_regular_file(path)) RemoveUninstallFile(path);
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
