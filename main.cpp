#define WIN32_LEAN_AND_MEAN
#define _WIN32_WINNT 0x0601
#define _WIN32_IE 0x0600
#include <windows.h>
#include <shellapi.h>
#include <wbemidl.h>
#include <taskschd.h>
#include <new>

namespace {

constexpr wchar_t kWindowClass[] = L"LenovoIdeaPadChargingTrayWindow";
constexpr wchar_t kMutexName[] = L"Local\\LenovoIdeaPadChargingTray";
constexpr wchar_t kRegistryPath[] = L"Software\\LenovoIdeaPadChargingTray";
constexpr wchar_t kRegistryValue[] = L"LastMode";
constexpr wchar_t kStartupKey[] = L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";
constexpr wchar_t kStartupValue[] = L"LenovoIdeaPadChargingTray";
constexpr wchar_t kEnergyDevice[] = L"\\\\.\\EnergyDrv";
constexpr DWORD kChargeIoctl = 0x831020F8;
constexpr DWORD kReadCommand = 0xFF;
constexpr UINT kTrayId = 1;
constexpr UINT kTrayMessage = WM_APP + 1;
constexpr UINT kDeviceCompleteMessage = WM_APP + 2;
constexpr UINT kNormalCommand = 1001;
constexpr UINT kRapidCommand = 1002;
constexpr UINT kConservationCommand = 1003;
constexpr UINT kExitCommand = 1004;
constexpr UINT kStartupCommand = 1005;
constexpr UINT kQuietCommand = 1010;
constexpr UINT kBalanceCommand = 1011;
constexpr UINT kPerformanceCommand = 1012;
constexpr int kIconSize = 16;

enum class ChargeMode : DWORD {
    Unknown = 0,
    Normal,
    Rapid,
    Conservation
};

enum class ThermalMode : DWORD {
    Unknown = 0,
    Quiet,
    Balance,
    Performance
};

enum class WorkKind : DWORD {
    Startup,
    Refresh,
    SetMode,
    SetThermalMode
};

struct WorkRequest {
    HWND window;
    WorkKind kind;
    ChargeMode requested;
    ThermalMode requestedThermal;
    DWORD operationId;
};

struct WorkResult {
    WorkKind kind;
    ChargeMode mode;
    ChargeMode requested;
    ThermalMode thermalMode;
    ThermalMode requestedThermal;
    DWORD operationId;
    DWORD error;
    DWORD thermalError;
    HRESULT thermalHresult;
    const wchar_t* thermalStage;
    bool success;
};

HWND g_window = nullptr;
HANDLE g_mutex = nullptr;
HANDLE g_worker = nullptr;
HMENU g_activeMenu = nullptr;
UINT g_taskbarCreatedMessage = 0;
ChargeMode g_mode = ChargeMode::Unknown;
ThermalMode g_thermalMode = ThermalMode::Unknown;
DWORD g_lastError = ERROR_SUCCESS;
DWORD g_thermalError = ERROR_SUCCESS;
HRESULT g_thermalHresult = S_OK;
const wchar_t* g_thermalStage = nullptr;
DWORD g_preferenceError = ERROR_SUCCESS;
DWORD g_startupError = ERROR_SUCCESS;
DWORD g_nextOperationId = 0;
DWORD g_currentOperationId = 0;
bool g_trayAdded = false;
bool g_operationPending = false;
bool g_startupEnabled = false;
WorkKind g_pendingKind = WorkKind::Refresh;
WorkResult g_workerResult{};
HICON g_icons[4]{};
wchar_t g_tooltip[128]{};
wchar_t g_menuStatus[128]{};
const wchar_t kGameZoneClass[] = L"LENOVO_GAMEZONE_DATA";

const wchar_t* ThermalModeName(ThermalMode mode) {
    switch (mode) {
    case ThermalMode::Quiet: return L"Quiet mode";
    case ThermalMode::Balance: return L"Balance mode";
    case ThermalMode::Performance: return L"Performance mode";
    default: return L"Thermal mode unavailable";
    }
}

DWORD WmiError(HRESULT result) {
    if (result == WBEM_E_ACCESS_DENIED || result == E_ACCESSDENIED) return ERROR_ACCESS_DENIED;
    if (HRESULT_FACILITY(result) == FACILITY_WIN32) {
        const DWORD code = HRESULT_CODE(result);
        return code == ERROR_SUCCESS ? ERROR_GEN_FAILURE : code;
    }
    return ERROR_GEN_FAILURE;
}

bool IsProcessElevated() {
    HANDLE token = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token)) {
        return false;
    }
    TOKEN_ELEVATION elevation{};
    DWORD size = 0;
    const BOOL ok = GetTokenInformation(token, TokenElevation, &elevation, sizeof(elevation), &size);
    CloseHandle(token);
    return ok && elevation.TokenIsElevated != 0;
}

bool PerformanceModeAllowed(DWORD& error) {
    SYSTEM_POWER_STATUS status{};
    if (!GetSystemPowerStatus(&status)) {
        error = GetLastError();
        return false;
    }
    if (status.ACLineStatus != 1) {
        error = ERROR_NOT_READY;
        return false;
    }
    return true;
}

ThermalMode ThermalModeFromValue(LONG value) {
    switch (value) {
    case 1: return ThermalMode::Quiet;
    case 2: return ThermalMode::Balance;
    case 3: return ThermalMode::Performance;
    default: return ThermalMode::Unknown;
    }
}

LONG ThermalModeValue(ThermalMode mode) {
    switch (mode) {
    case ThermalMode::Quiet: return 1;
    case ThermalMode::Balance: return 2;
    case ThermalMode::Performance: return 3;
    default: return 0;
    }
}

class LenovoThermalWmi {
public:
    bool Open(DWORD& error) {
        lastHresult_ = S_OK;
        lastStage_ = nullptr;

        HRESULT hr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        if (hr == RPC_E_CHANGED_MODE) {
            initialized_ = false;
        } else if (FAILED(hr)) {
            return Fail(L"CoInitializeEx", hr, error);
        } else {
            initialized_ = true;
        }

        hr = CoInitializeSecurity(nullptr, -1, nullptr, nullptr,
            RPC_C_AUTHN_LEVEL_DEFAULT, RPC_C_IMP_LEVEL_IMPERSONATE,
            nullptr, EOAC_NONE, nullptr);
        if (FAILED(hr) && hr != RPC_E_TOO_LATE) {
            return Fail(L"CoInitializeSecurity", hr, error);
        }

        IWbemLocator* locator = nullptr;
        hr = CoCreateInstance(CLSID_WbemLocator, nullptr, CLSCTX_INPROC_SERVER,
            IID_IWbemLocator, reinterpret_cast<void**>(&locator));
        if (FAILED(hr)) {
            return Fail(L"CoCreateInstance", hr, error);
        }

        BSTR resource = SysAllocString(L"ROOT\\WMI");
        hr = locator->ConnectServer(resource, nullptr, nullptr, nullptr, 0,
            nullptr, nullptr, &services_);
        SysFreeString(resource);
        locator->Release();
        if (FAILED(hr)) {
            return Fail(L"ConnectServer", hr, error);
        }
        hr = CoSetProxyBlanket(services_, RPC_C_AUTHN_WINNT, RPC_C_AUTHZ_NONE,
            nullptr, RPC_C_AUTHN_LEVEL_CALL, RPC_C_IMP_LEVEL_IMPERSONATE,
            nullptr, EOAC_NONE);
        if (FAILED(hr)) {
            return Fail(L"CoSetProxyBlanket(services)", hr, error);
        }

        BSTR queryLanguage = SysAllocString(L"WQL");
        BSTR query = SysAllocString(L"SELECT * FROM LENOVO_GAMEZONE_DATA");
        IEnumWbemClassObject* enumerator = nullptr;
        hr = services_->ExecQuery(queryLanguage, query,
            WBEM_FLAG_FORWARD_ONLY | WBEM_FLAG_RETURN_IMMEDIATELY,
            nullptr, &enumerator);
        SysFreeString(queryLanguage);
        SysFreeString(query);
        if (FAILED(hr)) {
            return Fail(L"ExecQuery", hr, error);
        }
        hr = CoSetProxyBlanket(enumerator, RPC_C_AUTHN_WINNT, RPC_C_AUTHZ_NONE,
            nullptr, RPC_C_AUTHN_LEVEL_CALL, RPC_C_IMP_LEVEL_IMPERSONATE,
            nullptr, EOAC_NONE);
        if (FAILED(hr) && hr != E_NOINTERFACE) {
            enumerator->Release();
            return Fail(L"CoSetProxyBlanket(enum)", hr, error);
        }

        IWbemClassObject* instance = nullptr;
        ULONG returned = 0;
        hr = enumerator->Next(10000, 1, &instance, &returned);
        enumerator->Release();
        if (FAILED(hr) || returned != 1 || instance == nullptr) {
            if (instance != nullptr) instance->Release();
            return Fail(L"Next", FAILED(hr) ? hr : HRESULT_FROM_WIN32(ERROR_NOT_FOUND), error);
        }
        VARIANT path;
        VariantInit(&path);
        hr = instance->Get(L"__PATH", 0, &path, nullptr, nullptr);
        if (SUCCEEDED(hr) && path.vt == VT_BSTR) {
            instancePath_ = SysAllocString(path.bstrVal);
        }
        VariantClear(&path);
        instance->Release();
        if (instancePath_ == nullptr) {
            return Fail(L"Get(__PATH)", FAILED(hr) ? hr : HRESULT_FROM_WIN32(ERROR_NOT_FOUND), error);
        }
        return true;
    }

    ~LenovoThermalWmi() {
        if (instancePath_ != nullptr) SysFreeString(instancePath_);
        if (services_ != nullptr) services_->Release();
        if (initialized_) CoUninitialize();
    }

    HRESULT LastHresult() const { return lastHresult_; }
    const wchar_t* LastStage() const { return lastStage_; }

    bool Query(ThermalMode& mode, DWORD& error) {
        VARIANT output;
        VariantInit(&output);
        if (!Invoke(L"GetSmartFanMode", nullptr, output, error)) {
            VariantClear(&output);
            return false;
        }
        VARIANT converted;
        VariantInit(&converted);
        const HRESULT convertHr = VariantChangeType(&converted, &output, 0, VT_I4);
        VariantClear(&output);
        if (FAILED(convertHr)) {
            VariantClear(&converted);
            return Fail(L"GetSmartFanMode(type)", convertHr, error);
        }
        mode = ThermalModeFromValue(converted.lVal);
        VariantClear(&converted);
        if (mode == ThermalMode::Unknown) {
            return Fail(L"GetSmartFanMode(value)", HRESULT_FROM_WIN32(ERROR_INVALID_DATA), error);
        }
        return true;
    }

    bool Set(ThermalMode mode, DWORD& error) {
        IWbemClassObject* classObject = nullptr;
        BSTR className = SysAllocString(kGameZoneClass);
        HRESULT hr = services_->GetObject(className, 0, nullptr, &classObject, nullptr);
        SysFreeString(className);
        if (FAILED(hr)) return Fail(L"GetObject", hr, error);

        IWbemClassObject* inDefinition = nullptr;
        hr = classObject->GetMethod(L"SetSmartFanMode", 0, &inDefinition, nullptr);
        classObject->Release();
        if (FAILED(hr) || inDefinition == nullptr) {
            return Fail(L"GetMethod", FAILED(hr) ? hr : HRESULT_FROM_WIN32(ERROR_NOT_FOUND), error);
        }
        IWbemClassObject* input = nullptr;
        hr = inDefinition->SpawnInstance(0, &input);
        inDefinition->Release();
        if (FAILED(hr)) return Fail(L"SpawnInstance", hr, error);

        VARIANT value;
        VariantInit(&value);
        value.vt = VT_I4;
        value.lVal = ThermalModeValue(mode);
        hr = input->Put(L"Data", 0, &value, 0);
        if (FAILED(hr)) {
            input->Release();
            return Fail(L"Put(Data)", hr, error);
        }

        VARIANT output;
        VariantInit(&output);
        const bool invoked = Invoke(L"SetSmartFanMode", input, output, error, false);
        input->Release();
        VariantClear(&output);
        return invoked;
    }

private:
    bool Fail(const wchar_t* stage, HRESULT hr, DWORD& error) {
        lastStage_ = stage;
        lastHresult_ = hr;
        error = WmiError(hr);
        return false;
    }

    bool Invoke(const wchar_t* method, IWbemClassObject* input,
                VARIANT& output, DWORD& error, bool requireData = true) {
        BSTR methodName = SysAllocString(method);
        IWbemClassObject* result = nullptr;
        HRESULT hr = services_->ExecMethod(instancePath_, methodName, 0, nullptr, input, &result, nullptr);
        SysFreeString(methodName);
        if (FAILED(hr)) {
            if (result != nullptr) result->Release();
            return Fail(L"ExecMethod", hr, error);
        }
        if (result == nullptr) {
            if (!requireData) return true;
            return Fail(L"ExecMethod", E_FAIL, error);
        }

        VARIANT returnValue;
        VariantInit(&returnValue);
        hr = result->Get(L"ReturnValue", 0, &returnValue, nullptr, nullptr);
        bool succeeded = (hr == WBEM_E_NOT_FOUND);
        if (SUCCEEDED(hr)) {
            if (returnValue.vt == VT_BOOL) {
                succeeded = returnValue.boolVal == VARIANT_TRUE;
            } else if (returnValue.vt == VT_UI4) {
                succeeded = returnValue.ulVal != 0;
            } else if (returnValue.vt == VT_I4) {
                succeeded = returnValue.lVal != 0;
            }
        }
        VariantClear(&returnValue);
        if ((FAILED(hr) && hr != WBEM_E_NOT_FOUND) || !succeeded) {
            result->Release();
            return Fail(L"ReturnValue", FAILED(hr) ? hr : E_FAIL, error);
        }

        hr = result->Get(L"Data", 0, &output, nullptr, nullptr);
        result->Release();
        if (FAILED(hr) && !requireData) return true;
        if (FAILED(hr)) {
            return Fail(L"Get(Data)", hr, error);
        }
        return true;
    }

    IWbemServices* services_ = nullptr;
    BSTR instancePath_ = nullptr;
    HRESULT lastHresult_ = S_OK;
    const wchar_t* lastStage_ = nullptr;
    bool initialized_ = false;
};

int ModeIndex(ChargeMode mode) {
    switch (mode) {
    case ChargeMode::Normal: return 0;
    case ChargeMode::Rapid: return 1;
    case ChargeMode::Conservation: return 2;
    default: return 3;
    }
}

const wchar_t* ModeName(ChargeMode mode) {
    switch (mode) {
    case ChargeMode::Normal: return L"Normal charging";
    case ChargeMode::Rapid: return L"Rapid charging";
    case ChargeMode::Conservation: return L"Conservation mode";
    default: return L"Charging state unavailable";
    }
}

ChargeMode ModeFromString(const wchar_t* value) {
    if (lstrcmpiW(value, L"Normal") == 0) return ChargeMode::Normal;
    if (lstrcmpiW(value, L"Rapid") == 0) return ChargeMode::Rapid;
    if (lstrcmpiW(value, L"Conservation") == 0) return ChargeMode::Conservation;
    return ChargeMode::Unknown;
}

const wchar_t* ModeToString(ChargeMode mode) {
    switch (mode) {
    case ChargeMode::Normal: return L"Normal";
    case ChargeMode::Rapid: return L"Rapid";
    case ChargeMode::Conservation: return L"Conservation";
    default: return L"";
    }
}

class EnergyDevice {
public:
    EnergyDevice() : handle_(INVALID_HANDLE_VALUE) {}

    ~EnergyDevice() {
        if (handle_ != INVALID_HANDLE_VALUE) {
            CloseHandle(handle_);
        }
    }

    bool Open(DWORD& error) {
        handle_ = CreateFileW(
            kEnergyDevice,
            GENERIC_READ | GENERIC_WRITE,
            FILE_SHARE_READ | FILE_SHARE_WRITE,
            nullptr,
            OPEN_EXISTING,
            FILE_ATTRIBUTE_NORMAL,
            nullptr);
        if (handle_ == INVALID_HANDLE_VALUE) {
            error = GetLastError();
            return false;
        }
        return true;
    }

    bool Query(ChargeMode& mode, DWORD& error) {
        DWORD raw = 0;
        if (!Ioctl(kReadCommand, raw, error, true)) {
            mode = ChargeMode::Unknown;
            return false;
        }

        const DWORD state = ((raw & 0x000000FF) << 24) |
                            ((raw & 0x0000FF00) << 8) |
                            ((raw & 0x00FF0000) >> 8) |
                            ((raw & 0xFF000000) >> 24);

        if ((state & (1u << 17)) != 0) {
            mode = (state & (1u << 26)) != 0
                ? ChargeMode::Rapid
                : ChargeMode::Normal;
            return true;
        }
        if ((state & (1u << 29)) != 0) {
            mode = ChargeMode::Conservation;
            return true;
        }

        mode = ChargeMode::Unknown;
        error = ERROR_INVALID_DATA;
        return false;
    }

    bool Send(DWORD command, DWORD& error) {
        DWORD ignored = 0;
        return Ioctl(command, ignored, error, false);
    }

private:
    bool Ioctl(DWORD command, DWORD& output, DWORD& error, bool requireOutput) {
        DWORD returned = 0;
        if (!DeviceIoControl(
                handle_,
                kChargeIoctl,
                &command,
                sizeof(command),
                &output,
                sizeof(output),
                &returned,
                nullptr)) {
            error = GetLastError();
            return false;
        }
        if (requireOutput && returned != sizeof(output)) {
            error = ERROR_INVALID_DATA;
            return false;
        }
        return true;
    }

    HANDLE handle_;
};

bool LoadSavedMode(ChargeMode& mode) {
    HKEY key = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, kRegistryPath, 0, KEY_QUERY_VALUE, &key) != ERROR_SUCCESS) {
        return false;
    }

    wchar_t value[32]{};
    DWORD type = 0;
    DWORD size = sizeof(value);
    const LONG status = RegQueryValueExW(
        key,
        kRegistryValue,
        nullptr,
        &type,
        reinterpret_cast<BYTE*>(value),
        &size);
    RegCloseKey(key);

    if (status != ERROR_SUCCESS || type != REG_SZ || size < sizeof(wchar_t) || size > sizeof(value)) {
        return false;
    }

    value[(size / sizeof(wchar_t)) - 1] = L'\0';
    mode = ModeFromString(value);
    return mode != ChargeMode::Unknown;
}

DWORD SaveMode(ChargeMode mode) {
    HKEY key = nullptr;
    LONG status = RegCreateKeyExW(
        HKEY_CURRENT_USER,
        kRegistryPath,
        0,
        nullptr,
        REG_OPTION_NON_VOLATILE,
        KEY_SET_VALUE,
        nullptr,
        &key,
        nullptr);
    if (status != ERROR_SUCCESS) {
        return static_cast<DWORD>(status);
    }

    const wchar_t* value = ModeToString(mode);
    status = RegSetValueExW(
        key,
        kRegistryValue,
        0,
        REG_SZ,
        reinterpret_cast<const BYTE*>(value),
        static_cast<DWORD>((lstrlenW(value) + 1) * sizeof(wchar_t)));
    RegCloseKey(key);
    return static_cast<DWORD>(status);
}

DWORD HresultToWin32(HRESULT hr) {
    if (HRESULT_FACILITY(hr) == FACILITY_WIN32) {
        const DWORD code = HRESULT_CODE(hr);
        return code == ERROR_SUCCESS ? ERROR_GEN_FAILURE : code;
    }
    return ERROR_GEN_FAILURE;
}

class TaskSchedulerSession {
public:
    bool Open(DWORD& error) {
        const HRESULT initHr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
        if (initHr == S_OK || initHr == S_FALSE) {
            initialized_ = true;
        } else if (initHr != RPC_E_CHANGED_MODE) {
            error = HresultToWin32(initHr);
            return false;
        }

        HRESULT hr = CoCreateInstance(
            CLSID_TaskScheduler,
            nullptr,
            CLSCTX_INPROC_SERVER,
            IID_ITaskService,
            reinterpret_cast<void**>(&service_));
        if (FAILED(hr) || service_ == nullptr) {
            error = HresultToWin32(hr);
            return false;
        }

        VARIANT empty;
        VariantInit(&empty);
        hr = service_->Connect(empty, empty, empty, empty);
        if (FAILED(hr)) {
            error = HresultToWin32(hr);
            return false;
        }

        BSTR rootPath = SysAllocString(L"\\");
        hr = service_->GetFolder(rootPath, &rootFolder_);
        SysFreeString(rootPath);
        if (FAILED(hr) || rootFolder_ == nullptr) {
            error = HresultToWin32(hr);
            return false;
        }
        return true;
    }

    ~TaskSchedulerSession() {
        if (rootFolder_ != nullptr) rootFolder_->Release();
        if (service_ != nullptr) service_->Release();
        if (initialized_) CoUninitialize();
    }

    ITaskService* Service() const { return service_; }
    ITaskFolder* RootFolder() const { return rootFolder_; }

private:
    ITaskService* service_ = nullptr;
    ITaskFolder* rootFolder_ = nullptr;
    bool initialized_ = false;
};

void RemoveLegacyRunStartupEntry() {
    HKEY key = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, kStartupKey, 0, KEY_SET_VALUE, &key) == ERROR_SUCCESS) {
        RegDeleteValueW(key, kStartupValue);
        RegCloseKey(key);
    }
}

DWORD ReadStartupEnabled(bool& enabled) {
    enabled = false;
    DWORD error = ERROR_SUCCESS;
    TaskSchedulerSession scheduler;
    if (!scheduler.Open(error)) return error;

    BSTR taskName = SysAllocString(kStartupValue);
    IRegisteredTask* task = nullptr;
    const HRESULT hr = scheduler.RootFolder()->GetTask(taskName, &task);
    SysFreeString(taskName);

    if (hr == HRESULT_FROM_WIN32(ERROR_FILE_NOT_FOUND) ||
        hr == HRESULT_FROM_WIN32(ERROR_PATH_NOT_FOUND)) {
        return ERROR_SUCCESS;
    }
    if (FAILED(hr) || task == nullptr) {
        return HresultToWin32(hr);
    }

    VARIANT_BOOL taskEnabled = VARIANT_FALSE;
    const HRESULT enabledHr = task->get_Enabled(&taskEnabled);
    task->Release();
    if (FAILED(enabledHr)) {
        return HresultToWin32(enabledHr);
    }

    enabled = (taskEnabled == VARIANT_TRUE);
    return ERROR_SUCCESS;
}

void RefreshStartupState() {
    bool enabled = false;
    g_startupError = ReadStartupEnabled(enabled);
    if (g_startupError == ERROR_SUCCESS) {
        g_startupEnabled = enabled;
    }
}

DWORD SetStartupEnabled(bool enabled) {
    RemoveLegacyRunStartupEntry();

    DWORD error = ERROR_SUCCESS;
    TaskSchedulerSession scheduler;
    if (!scheduler.Open(error)) return error;

    BSTR taskName = SysAllocString(kStartupValue);
    if (!enabled) {
        const HRESULT hr = scheduler.RootFolder()->DeleteTask(taskName, 0);
        SysFreeString(taskName);
        if (hr == HRESULT_FROM_WIN32(ERROR_FILE_NOT_FOUND) ||
            hr == HRESULT_FROM_WIN32(ERROR_PATH_NOT_FOUND)) {
            return ERROR_SUCCESS;
        }
        return FAILED(hr) ? HresultToWin32(hr) : ERROR_SUCCESS;
    }

    wchar_t executable[MAX_PATH]{};
    const DWORD length = GetModuleFileNameW(
        nullptr, executable, static_cast<DWORD>(sizeof(executable) / sizeof(executable[0])));
    if (length == 0) {
        SysFreeString(taskName);
        return GetLastError();
    }
    if (length >= sizeof(executable) / sizeof(executable[0])) {
        SysFreeString(taskName);
        return ERROR_BUFFER_OVERFLOW;
    }

    ITaskDefinition* taskDef = nullptr;
    HRESULT hr = scheduler.Service()->NewTask(0, &taskDef);
    if (FAILED(hr) || taskDef == nullptr) {
        SysFreeString(taskName);
        return HresultToWin32(hr);
    }

    IPrincipal* principal = nullptr;
    if (SUCCEEDED(taskDef->get_Principal(&principal)) && principal != nullptr) {
        principal->put_LogonType(TASK_LOGON_INTERACTIVE_TOKEN);
        principal->put_RunLevel(TASK_RUNLEVEL_HIGHEST);
        principal->Release();
    }

    ITaskSettings* settings = nullptr;
    if (SUCCEEDED(taskDef->get_Settings(&settings)) && settings != nullptr) {
        settings->put_DisallowStartIfOnBatteries(VARIANT_FALSE);
        settings->put_StopIfGoingOnBatteries(VARIANT_FALSE);
        settings->put_AllowDemandStart(VARIANT_TRUE);
        settings->put_StartWhenAvailable(VARIANT_TRUE);
        BSTR noLimit = SysAllocString(L"PT0S");
        if (noLimit != nullptr) {
            settings->put_ExecutionTimeLimit(noLimit);
            SysFreeString(noLimit);
        }
        settings->Release();
    }

    ITriggerCollection* triggers = nullptr;
    hr = taskDef->get_Triggers(&triggers);
    if (SUCCEEDED(hr) && triggers != nullptr) {
        ITrigger* trigger = nullptr;
        hr = triggers->Create(TASK_TRIGGER_LOGON, &trigger);
        if (SUCCEEDED(hr) && trigger != nullptr) {
            ILogonTrigger* logonTrigger = nullptr;
            if (SUCCEEDED(trigger->QueryInterface(IID_ILogonTrigger, reinterpret_cast<void**>(&logonTrigger))) &&
                logonTrigger != nullptr) {
                wchar_t userName[256]{};
                DWORD userLen = static_cast<DWORD>(sizeof(userName) / sizeof(userName[0]));
                if (GetUserNameW(userName, &userLen)) {
                    BSTR userBstr = SysAllocString(userName);
                    if (userBstr != nullptr) {
                        logonTrigger->put_UserId(userBstr);
                        SysFreeString(userBstr);
                    }
                }
                logonTrigger->Release();
            }
            trigger->Release();
        }
        triggers->Release();
    }
    if (FAILED(hr)) {
        taskDef->Release();
        SysFreeString(taskName);
        return HresultToWin32(hr);
    }

    IActionCollection* actions = nullptr;
    hr = taskDef->get_Actions(&actions);
    if (SUCCEEDED(hr) && actions != nullptr) {
        IAction* action = nullptr;
        hr = actions->Create(TASK_ACTION_EXEC, &action);
        if (SUCCEEDED(hr) && action != nullptr) {
            IExecAction* execAction = nullptr;
            hr = action->QueryInterface(IID_IExecAction, reinterpret_cast<void**>(&execAction));
            if (SUCCEEDED(hr) && execAction != nullptr) {
                BSTR exeBstr = SysAllocString(executable);
                if (exeBstr != nullptr) {
                    hr = execAction->put_Path(exeBstr);
                    SysFreeString(exeBstr);
                } else {
                    hr = E_OUTOFMEMORY;
                }
                execAction->Release();
            }
            action->Release();
        }
        actions->Release();
    }
    if (FAILED(hr)) {
        taskDef->Release();
        SysFreeString(taskName);
        return HresultToWin32(hr);
    }

    VARIANT empty;
    VariantInit(&empty);
    IRegisteredTask* registeredTask = nullptr;
    hr = scheduler.RootFolder()->RegisterTaskDefinition(
        taskName,
        taskDef,
        TASK_CREATE_OR_UPDATE,
        empty,
        empty,
        TASK_LOGON_INTERACTIVE_TOKEN,
        empty,
        &registeredTask);
    if (registeredTask != nullptr) registeredTask->Release();
    taskDef->Release();
    SysFreeString(taskName);
    return FAILED(hr) ? HresultToWin32(hr) : ERROR_SUCCESS;
}

void ShowStartupError(DWORD error) {
    wchar_t message[160]{};
    wsprintfW(
        message,
        L"Could not update the Start on boot setting (Win32 error %lu).",
        error);
    MessageBoxW(g_window, message, L"Lenovo Charging", MB_OK | MB_ICONERROR);
}

bool ApplyMode(EnergyDevice& device, ChargeMode current, ChargeMode target,
               ChargeMode& observed, DWORD& error) {
    DWORD commands[2]{};
    UINT commandCount = 0;

    if (target == ChargeMode::Conservation) {
        if (current == ChargeMode::Rapid) commands[commandCount++] = 0x8;
        commands[commandCount++] = 0x3;
    } else if (target == ChargeMode::Normal) {
        commands[commandCount++] =
            current == ChargeMode::Conservation ? 0x5 : 0x8;
    } else if (target == ChargeMode::Rapid) {
        if (current == ChargeMode::Conservation) commands[commandCount++] = 0x5;
        commands[commandCount++] = 0x7;
    } else {
        error = ERROR_INVALID_PARAMETER;
        observed = current;
        return false;
    }

    for (UINT i = 0; i < commandCount; ++i) {
        if (!device.Send(commands[i], error)) {
            DWORD queryError = ERROR_SUCCESS;
            device.Query(observed, queryError);
            return false;
        }
    }

    for (int attempt = 0; attempt < 10; ++attempt) {
        DWORD queryError = ERROR_SUCCESS;
        if (device.Query(observed, queryError) && observed == target) {
            return true;
        }
        if (queryError != ERROR_SUCCESS) {
            error = queryError;
        }
        if (attempt < 9) Sleep(50);
    }

    if (error == ERROR_SUCCESS) error = ERROR_TIMEOUT;
    return false;
}

DWORD WINAPI DeviceWorker(void* parameter) {
    WorkRequest* request = static_cast<WorkRequest*>(parameter);
    WorkResult result{};
    result.kind = request->kind;
    result.mode = ChargeMode::Unknown;
    result.thermalMode = ThermalMode::Unknown;
    result.requested = request->requested;
    result.requestedThermal = request->requestedThermal;
    result.operationId = request->operationId;
    result.error = ERROR_SUCCESS;
    result.thermalError = ERROR_SUCCESS;
    result.thermalHresult = S_OK;
    result.thermalStage = nullptr;
    result.success = false;

    if (request->kind != WorkKind::SetThermalMode) {
      EnergyDevice device;
      if (device.Open(result.error)) {
        ChargeMode current = ChargeMode::Unknown;
        if (device.Query(current, result.error)) {
            result.mode = current;
            result.success = true;

            if (request->kind == WorkKind::Startup) {
                ChargeMode saved = ChargeMode::Unknown;
                if (LoadSavedMode(saved) && saved != current) {
                    result.success = ApplyMode(device, current, saved, result.mode, result.error);
                }
            } else if (request->kind == WorkKind::SetMode &&
                       request->requested != current) {
                result.success = ApplyMode(
                    device, current, request->requested, result.mode, result.error);
            }
        }
      }
    }

    LenovoThermalWmi wmi;
    if (wmi.Open(result.thermalError) &&
        wmi.Query(result.thermalMode, result.thermalError) &&
        request->kind == WorkKind::SetThermalMode &&
        request->requestedThermal != result.thermalMode) {
        if (wmi.Set(request->requestedThermal, result.thermalError)) {
            bool verified = false;
            for (int attempt = 0; attempt < 10; ++attempt) {
                ThermalMode observed = ThermalMode::Unknown;
                DWORD queryError = ERROR_SUCCESS;
                if (wmi.Query(observed, queryError)) {
                    result.thermalMode = observed;
                    if (observed == request->requestedThermal) {
                        verified = true;
                        break;
                    }
                } else {
                    result.thermalError = queryError;
                }
                if (attempt < 9) Sleep(50);
            }
            result.success = verified;
            if (!verified && result.thermalError == ERROR_SUCCESS) {
                result.thermalError = ERROR_TIMEOUT;
                result.thermalHresult = HRESULT_FROM_WIN32(ERROR_TIMEOUT);
                result.thermalStage = L"Verify";
            }
        }
    }
    if (result.thermalError != ERROR_SUCCESS && result.thermalHresult == S_OK) {
        result.thermalHresult = wmi.LastHresult();
        result.thermalStage = wmi.LastStage();
    }

    g_workerResult = result;
    const HWND window = request->window;
    const DWORD operationId = request->operationId;
    delete request;
    PostMessageW(window, kDeviceCompleteMessage, operationId, 0);
    return 0;
}

bool StartWorker(WorkKind kind, ChargeMode requested,
                 ThermalMode requestedThermal = ThermalMode::Unknown) {
    if (g_worker != nullptr) return false;

    ++g_nextOperationId;
    if (g_nextOperationId == 0) ++g_nextOperationId;
    g_currentOperationId = g_nextOperationId;
    WorkRequest* request = new (std::nothrow) WorkRequest{
        g_window, kind, requested, requestedThermal, g_currentOperationId
    };
    if (request == nullptr) {
        g_lastError = ERROR_NOT_ENOUGH_MEMORY;
        return false;
    }

    g_pendingKind = kind;
    g_operationPending = true;
    g_lastError = ERROR_SUCCESS;

    g_worker = CreateThread(nullptr, 0, DeviceWorker, request, 0, nullptr);
    if (g_worker == nullptr) {
        g_lastError = GetLastError();
        g_operationPending = false;
        delete request;
        return false;
    }
    return true;
}

void SetPixel(DWORD* pixels, int x, int y, DWORD color) {
    if (x >= 0 && x < kIconSize && y >= 0 && y < kIconSize) {
        pixels[y * kIconSize + x] = color;
    }
}

HICON CreateModeIcon(ChargeMode mode) {
    BITMAPINFO info{};
    info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    info.bmiHeader.biWidth = kIconSize;
    info.bmiHeader.biHeight = -kIconSize;
    info.bmiHeader.biPlanes = 1;
    info.bmiHeader.biBitCount = 32;
    info.bmiHeader.biCompression = BI_RGB;

    DWORD* pixels = nullptr;
    HBITMAP colorBitmap = CreateDIBSection(
        nullptr, &info, DIB_RGB_COLORS, reinterpret_cast<void**>(&pixels), nullptr, 0);
    if (colorBitmap == nullptr || pixels == nullptr) {
        if (colorBitmap != nullptr) DeleteObject(colorBitmap);
        return LoadIconW(nullptr, IDI_APPLICATION);
    }

    for (int i = 0; i < kIconSize * kIconSize; ++i) pixels[i] = 0;

    DWORD fill = 0xFF9A9A9A;
    if (mode == ChargeMode::Normal) fill = 0xFF4396F5;
    if (mode == ChargeMode::Rapid) fill = 0xFFFFB02E;
    if (mode == ChargeMode::Conservation) fill = 0xFF55B978;

    const DWORD outline = 0xFFEFEFEF;
    for (int y = 4; y <= 13; ++y) {
        for (int x = 2; x <= 13; ++x) {
            if (x == 2 || x == 13 || y == 4 || y == 13) {
                SetPixel(pixels, x, y, outline);
            } else {
                SetPixel(pixels, x, y, fill);
            }
        }
    }
    for (int y = 2; y <= 3; ++y) {
        for (int x = 6; x <= 9; ++x) SetPixel(pixels, x, y, outline);
    }

    BYTE maskBits[kIconSize * 2]{};
    HBITMAP maskBitmap = CreateBitmap(kIconSize, kIconSize, 1, 1, maskBits);
    if (maskBitmap == nullptr) {
        DeleteObject(colorBitmap);
        return LoadIconW(nullptr, IDI_APPLICATION);
    }

    ICONINFO iconInfo{};
    iconInfo.fIcon = TRUE;
    iconInfo.hbmColor = colorBitmap;
    iconInfo.hbmMask = maskBitmap;
    HICON icon = CreateIconIndirect(&iconInfo);
    DeleteObject(colorBitmap);
    DeleteObject(maskBitmap);
    return icon != nullptr ? icon : LoadIconW(nullptr, IDI_APPLICATION);
}

void UpdateTooltip() {
    if (g_operationPending) {
        lstrcpynW(
            g_tooltip,
            g_pendingKind == WorkKind::SetMode ? L"Applying charging mode..." :
            g_pendingKind == WorkKind::SetThermalMode ? L"Applying thermal mode..." :
            L"Reading charging and thermal modes...",
            static_cast<int>(sizeof(g_tooltip) / sizeof(g_tooltip[0])));
    } else if (g_preferenceError != ERROR_SUCCESS && g_lastError != ERROR_SUCCESS &&
               g_mode != ChargeMode::Unknown) {
        wsprintfW(g_tooltip, L"%s; operation failed (%lu), save failed (%lu)",
            ModeName(g_mode), g_lastError, g_preferenceError);
    } else if (g_preferenceError != ERROR_SUCCESS && g_mode != ChargeMode::Unknown) {
        wsprintfW(g_tooltip, L"%s; preference save failed (%lu)", ModeName(g_mode), g_preferenceError);
    } else if (g_lastError != ERROR_SUCCESS && g_mode != ChargeMode::Unknown) {
        wsprintfW(g_tooltip, L"%s; operation failed (%lu)", ModeName(g_mode), g_lastError);
    } else if (g_mode == ChargeMode::Unknown && g_lastError != ERROR_SUCCESS) {
        wsprintfW(g_tooltip, L"Charging state unavailable (Win32 error %lu)", g_lastError);
    } else if (g_mode != ChargeMode::Unknown && g_thermalMode == ThermalMode::Unknown &&
               FAILED(g_thermalHresult)) {
        wsprintfW(g_tooltip, L"%s; thermal unavailable (0x%08lX)",
            ModeName(g_mode), static_cast<unsigned long>(g_thermalHresult));
    } else {
        lstrcpynW(
            g_tooltip,
            ModeName(g_mode),
            static_cast<int>(sizeof(g_tooltip) / sizeof(g_tooltip[0])));
    }
}

bool AddTrayIcon() {
    NOTIFYICONDATAW data{};
    data.cbSize = sizeof(data);
    data.hWnd = g_window;
    data.uID = kTrayId;
    data.uFlags = NIF_MESSAGE | NIF_ICON | NIF_TIP | NIF_SHOWTIP;
    data.uCallbackMessage = kTrayMessage;
    data.hIcon = g_icons[ModeIndex(g_mode)];
    UpdateTooltip();
    lstrcpynW(data.szTip, g_tooltip, static_cast<int>(sizeof(data.szTip) / sizeof(data.szTip[0])));

    if (!Shell_NotifyIconW(NIM_ADD, &data)) return false;
    data.uVersion = NOTIFYICON_VERSION_4;
    Shell_NotifyIconW(NIM_SETVERSION, &data);
    g_trayAdded = true;
    return true;
}

void UpdateTrayIcon() {
    if (!g_trayAdded) {
        AddTrayIcon();
        return;
    }

    NOTIFYICONDATAW data{};
    data.cbSize = sizeof(data);
    data.hWnd = g_window;
    data.uID = kTrayId;
    data.uFlags = NIF_ICON | NIF_TIP | NIF_SHOWTIP;
    data.hIcon = g_icons[ModeIndex(g_mode)];
    UpdateTooltip();
    lstrcpynW(data.szTip, g_tooltip, static_cast<int>(sizeof(data.szTip) / sizeof(data.szTip[0])));
    if (!Shell_NotifyIconW(NIM_MODIFY, &data)) g_trayAdded = false;
}

void UpdateMenuState(HMENU menu) {
    if (menu == nullptr) return;

    if (g_operationPending) {
        lstrcpynW(
            g_menuStatus,
            g_pendingKind == WorkKind::SetMode ? L"Applying charging mode..." :
            g_pendingKind == WorkKind::SetThermalMode ? L"Applying thermal mode..." :
            L"Checking charging and thermal modes...",
            static_cast<int>(sizeof(g_menuStatus) / sizeof(g_menuStatus[0])));
    } else if (g_mode == ChargeMode::Unknown) {
        if (g_lastError != ERROR_SUCCESS) {
            wsprintfW(g_menuStatus, L"Unavailable (Win32 error %lu)", g_lastError);
        } else {
            lstrcpynW(g_menuStatus, L"Charging state unavailable",
                static_cast<int>(sizeof(g_menuStatus) / sizeof(g_menuStatus[0])));
        }
    } else if (g_preferenceError != ERROR_SUCCESS && g_lastError != ERROR_SUCCESS) {
        wsprintfW(g_menuStatus, L"%s; operation failed (%lu), save failed (%lu)",
            ModeName(g_mode), g_lastError, g_preferenceError);
    } else if (g_preferenceError != ERROR_SUCCESS) {
        wsprintfW(g_menuStatus, L"%s; save failed (%lu)", ModeName(g_mode), g_preferenceError);
    } else if (g_lastError != ERROR_SUCCESS) {
        wsprintfW(g_menuStatus, L"%s; operation failed (%lu)", ModeName(g_mode), g_lastError);
    } else {
        lstrcpynW(
            g_menuStatus,
            ModeName(g_mode),
            static_cast<int>(sizeof(g_menuStatus) / sizeof(g_menuStatus[0])));
    }

    // MENUITEMINFOW statusItem{};
    // statusItem.cbSize = sizeof(statusItem);
    // statusItem.fMask = MIIM_STRING;
    // statusItem.dwTypeData = g_menuStatus;
    // SetMenuItemInfoW(menu, 0, FALSE, &statusItem);

    wchar_t thermalStatus[128]{};
    if (g_operationPending && g_pendingKind == WorkKind::SetThermalMode) {
        lstrcpynW(thermalStatus, L"Applying thermal mode...", 128);
    } else if (g_operationPending && g_thermalMode == ThermalMode::Unknown) {
        lstrcpynW(thermalStatus, L"Reading thermal mode...", 128);
    } else if (g_thermalMode == ThermalMode::Unknown) {
        if (g_thermalError == ERROR_ACCESS_DENIED && !IsProcessElevated())
            lstrcpynW(thermalStatus, L"Thermal modes require administrator rights", 128);
        else if (FAILED(g_thermalHresult) && g_thermalStage != nullptr)
            wsprintfW(thermalStatus, L"Thermal unavailable (%s: 0x%08lX)",
                g_thermalStage, static_cast<unsigned long>(g_thermalHresult));
        else if (g_thermalError != ERROR_SUCCESS)
            wsprintfW(thermalStatus, L"Thermal mode unavailable (error %lu)", g_thermalError);
        else
            lstrcpynW(thermalStatus, L"Thermal mode unavailable", 128);
    } else if (g_thermalError != ERROR_SUCCESS) {
        if (FAILED(g_thermalHresult) && g_thermalStage != nullptr)
            wsprintfW(thermalStatus, L"%s (%s: 0x%08lX)",
                ThermalModeName(g_thermalMode), g_thermalStage,
                static_cast<unsigned long>(g_thermalHresult));
        else
            wsprintfW(thermalStatus, L"%s; operation failed (%lu)",
                ThermalModeName(g_thermalMode), g_thermalError);
    } else {
        lstrcpynW(thermalStatus, ThermalModeName(g_thermalMode), 128);
    }
    // MENUITEMINFOW thermalStatusItem{};
    // thermalStatusItem.cbSize = sizeof(thermalStatusItem);
    // thermalStatusItem.fMask = MIIM_STRING;
    // thermalStatusItem.dwTypeData = thermalStatus;
    // SetMenuItemInfoW(menu, 6, TRUE, &thermalStatusItem);

    const bool enabled = !g_operationPending && g_mode != ChargeMode::Unknown;
    EnableMenuItem(menu, kNormalCommand, MF_BYCOMMAND | (enabled ? MF_ENABLED : MF_GRAYED));
    EnableMenuItem(menu, kConservationCommand, MF_BYCOMMAND | (enabled ? MF_ENABLED : MF_GRAYED));
    const bool rapidEnabled = enabled && g_mode != ChargeMode::Conservation;
    EnableMenuItem(menu, kRapidCommand, MF_BYCOMMAND | (rapidEnabled ? MF_ENABLED : MF_GRAYED));

    CheckMenuItem(menu, kNormalCommand, MF_BYCOMMAND | MF_UNCHECKED);
    CheckMenuItem(menu, kRapidCommand, MF_BYCOMMAND | MF_UNCHECKED);
    CheckMenuItem(menu, kConservationCommand, MF_BYCOMMAND | MF_UNCHECKED);
    if (g_mode != ChargeMode::Unknown) {
        const UINT checkedCommand =
            g_mode == ChargeMode::Normal ? kNormalCommand :
            g_mode == ChargeMode::Rapid ? kRapidCommand :
            kConservationCommand;
        CheckMenuRadioItem(
            menu, kNormalCommand, kConservationCommand, checkedCommand, MF_BYCOMMAND);
    }

    DWORD powerError = ERROR_SUCCESS;
    const bool performanceAvailable = PerformanceModeAllowed(powerError);
    const bool thermalEnabled = !g_operationPending && g_thermalMode != ThermalMode::Unknown;
    EnableMenuItem(menu, kQuietCommand, MF_BYCOMMAND | (thermalEnabled ? MF_ENABLED : MF_GRAYED));
    EnableMenuItem(menu, kBalanceCommand, MF_BYCOMMAND | (thermalEnabled ? MF_ENABLED : MF_GRAYED));
    EnableMenuItem(menu, kPerformanceCommand, MF_BYCOMMAND |
        (thermalEnabled && performanceAvailable ? MF_ENABLED : MF_GRAYED));
    const UINT thermalCommands[] = { kQuietCommand, kBalanceCommand, kPerformanceCommand };
    for (UINT command : thermalCommands) CheckMenuItem(menu, command, MF_BYCOMMAND | MF_UNCHECKED);
    if (g_thermalMode != ThermalMode::Unknown) {
        const UINT checkedThermal = g_thermalMode == ThermalMode::Quiet ? kQuietCommand :
            g_thermalMode == ThermalMode::Balance ? kBalanceCommand : kPerformanceCommand;
        CheckMenuRadioItem(menu, kQuietCommand, kPerformanceCommand, checkedThermal, MF_BYCOMMAND);
    }

    MENUITEMINFOW startupItem{};
    startupItem.cbSize = sizeof(startupItem);
    startupItem.fMask = MIIM_STRING | MIIM_STATE;
    wchar_t startupLabel[] = L"Start on boot";
    wchar_t unavailableLabel[] = L"Start on boot (status unavailable)";
    startupItem.dwTypeData = g_startupError == ERROR_SUCCESS
        ? startupLabel
        : unavailableLabel;
    startupItem.fState = g_startupEnabled ? MFS_CHECKED : MFS_UNCHECKED;
    SetMenuItemInfoW(menu, kStartupCommand, FALSE, &startupItem);
}

void FinishWorker();

void CompleteWorker() {
    if (!g_operationPending) return;

    FinishWorker();
    g_operationPending = false;
    const WorkResult result = g_workerResult;
    if (result.kind != WorkKind::SetThermalMode) {
        g_mode = result.mode;
        g_lastError = result.error;
    }
    g_thermalMode = result.thermalMode;
    g_thermalError = result.thermalError;
    g_thermalHresult = result.thermalHresult;
    g_thermalStage = result.thermalStage;

    if (result.kind == WorkKind::SetMode && result.success &&
        result.mode == result.requested) {
        g_preferenceError = SaveMode(result.mode);
    }

    UpdateTrayIcon();
    UpdateMenuState(g_activeMenu);
}

void ShowTrayMenu() {
    if (g_worker != nullptr && WaitForSingleObject(g_worker, 0) == WAIT_OBJECT_0) {
        CompleteWorker();
    }

    if (!g_operationPending &&
        (g_mode == ChargeMode::Unknown || g_thermalMode == ThermalMode::Unknown)) {
        if (!StartWorker(WorkKind::Refresh, ChargeMode::Unknown)) {
            if (g_mode == ChargeMode::Unknown) g_lastError = GetLastError();
        }
        UpdateTrayIcon();
    }
    RefreshStartupState();

    HMENU menu = CreatePopupMenu();
    if (menu == nullptr) {
        MessageBoxW(g_window, L"Unable to create the charging-mode menu.", L"Lenovo Charging",
            MB_OK | MB_ICONERROR);
        return;
    }

    // AppendMenuW(menu, MF_STRING | MF_GRAYED, 0, L"");
    // AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, kNormalCommand, L"Normal charging");
    AppendMenuW(menu, MF_STRING, kRapidCommand, L"Rapid charging");
    AppendMenuW(menu, MF_STRING, kConservationCommand, L"Conservation mode");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    // AppendMenuW(menu, MF_STRING | MF_GRAYED, 0, L"Thermal mode unavailable");
    AppendMenuW(menu, MF_STRING, kQuietCommand, L"Quiet mode");
    AppendMenuW(menu, MF_STRING, kBalanceCommand, L"Balance mode");
    AppendMenuW(menu, MF_STRING, kPerformanceCommand, L"Performance mode");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, kStartupCommand, L"Start on boot");
    AppendMenuW(menu, MF_STRING, kExitCommand, L"Exit");

    g_activeMenu = menu;
    UpdateMenuState(menu);

    POINT cursor{};
    GetCursorPos(&cursor);
    SetForegroundWindow(g_window);
    TrackPopupMenu(menu, TPM_RIGHTBUTTON, cursor.x, cursor.y, 0, g_window, nullptr);
    PostMessageW(g_window, WM_NULL, 0, 0);
    g_activeMenu = nullptr;
    DestroyMenu(menu);
}

void FinishWorker() {
    if (g_worker != nullptr) {
        WaitForSingleObject(g_worker, INFINITE);
        CloseHandle(g_worker);
        g_worker = nullptr;
    }
}

LRESULT CALLBACK WindowProc(HWND window, UINT message, WPARAM wParam, LPARAM lParam) {
    if (message != kDeviceCompleteMessage && g_operationPending && g_worker != nullptr &&
        WaitForSingleObject(g_worker, 0) == WAIT_OBJECT_0) {
        CompleteWorker();
    }

    if (g_taskbarCreatedMessage != 0 && message == g_taskbarCreatedMessage) {
        g_trayAdded = false;
        AddTrayIcon();
        return 0;
    }

    switch (message) {
    case kDeviceCompleteMessage: {
        if (static_cast<DWORD>(wParam) != g_currentOperationId) return 0;
        CompleteWorker();
        return 0;
    }
    case kTrayMessage:
        switch (LOWORD(lParam)) {
        case WM_RBUTTONUP:
        case WM_CONTEXTMENU:
        case WM_LBUTTONUP:
        case NIN_SELECT:
            ShowTrayMenu();
            break;
        default:
            break;
        }
        return 0;
    case WM_COMMAND:
        switch (LOWORD(wParam)) {
        case kNormalCommand:
            if (!g_operationPending && g_mode != ChargeMode::Unknown) {
                StartWorker(WorkKind::SetMode, ChargeMode::Normal);
            }
            UpdateMenuState(g_activeMenu);
            UpdateTrayIcon();
            return 0;
        case kRapidCommand:
            if (!g_operationPending && g_mode != ChargeMode::Unknown &&
                g_mode != ChargeMode::Conservation) {
                StartWorker(WorkKind::SetMode, ChargeMode::Rapid);
            }
            UpdateMenuState(g_activeMenu);
            UpdateTrayIcon();
            return 0;
        case kConservationCommand:
            if (!g_operationPending && g_mode != ChargeMode::Unknown) {
                StartWorker(WorkKind::SetMode, ChargeMode::Conservation);
            }
            UpdateMenuState(g_activeMenu);
            UpdateTrayIcon();
            return 0;
        case kQuietCommand:
        case kBalanceCommand:
        case kPerformanceCommand: {
            if (!g_operationPending && g_thermalMode != ThermalMode::Unknown) {
                const ThermalMode requested = LOWORD(wParam) == kQuietCommand
                    ? ThermalMode::Quiet
                    : LOWORD(wParam) == kBalanceCommand
                        ? ThermalMode::Balance
                        : ThermalMode::Performance;
                DWORD powerError = ERROR_SUCCESS;
                if (requested == ThermalMode::Performance &&
                    !PerformanceModeAllowed(powerError)) {
                    g_thermalError = powerError;
                    if (powerError == ERROR_NOT_READY) {
                        MessageBoxW(window,
                            L"Connect the AC adapter before selecting Performance mode.",
                            L"Lenovo Power Tools", MB_OK | MB_ICONINFORMATION);
                    }
                } else {
                    StartWorker(WorkKind::SetThermalMode, ChargeMode::Unknown, requested);
                }
            }
            UpdateMenuState(g_activeMenu);
            return 0;
        }
        case kExitCommand:
            PostMessageW(window, WM_CLOSE, 0, 0);
            return 0;
        case kStartupCommand: {
            RefreshStartupState();
            if (g_startupError != ERROR_SUCCESS) {
                ShowStartupError(g_startupError);
            } else {
                const bool requested = !g_startupEnabled;
                g_startupError = SetStartupEnabled(requested);
                if (g_startupError == ERROR_SUCCESS) {
                    RefreshStartupState();
                    if (g_startupError == ERROR_SUCCESS &&
                        g_startupEnabled != requested) {
                        g_startupError = ERROR_WRITE_FAULT;
                    }
                }
                if (g_startupError != ERROR_SUCCESS) {
                    ShowStartupError(g_startupError);
                }
            }
            UpdateMenuState(g_activeMenu);
            UpdateTrayIcon();
            return 0;
        }
        default:
            break;
        }
        break;
    case WM_POWERBROADCAST:
        if (wParam == PBT_APMRESUMEAUTOMATIC && !g_operationPending) {
            StartWorker(WorkKind::Refresh, ChargeMode::Unknown);
            UpdateTrayIcon();
        }
        return TRUE;
    case WM_CLOSE:
        FinishWorker();
        g_operationPending = false;
        DestroyWindow(window);
        return 0;
    case WM_DESTROY:
        if (g_trayAdded) {
            NOTIFYICONDATAW data{};
            data.cbSize = sizeof(data);
            data.hWnd = window;
            data.uID = kTrayId;
            Shell_NotifyIconW(NIM_DELETE, &data);
            g_trayAdded = false;
        }
        PostQuitMessage(0);
        return 0;
    default:
        break;
    }
    return DefWindowProcW(window, message, wParam, lParam);
}

void DestroyIcons() {
    for (HICON& icon : g_icons) {
        if (icon != nullptr && icon != LoadIconW(nullptr, IDI_APPLICATION)) {
            DestroyIcon(icon);
        }
        icon = nullptr;
    }
}

} // namespace

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, PWSTR, int) {
    // Initialize process-wide COM security before Shell_NotifyIconW or worker
    // threads so WMI proxies on ROOT\WMI always have impersonation rights.
    CoInitializeSecurity(nullptr, -1, nullptr, nullptr,
        RPC_C_AUTHN_LEVEL_DEFAULT, RPC_C_IMP_LEVEL_IMPERSONATE,
        nullptr, EOAC_NONE, nullptr);

    g_mutex = CreateMutexW(nullptr, TRUE, kMutexName);
    if (g_mutex == nullptr) {
        MessageBoxW(nullptr, L"Unable to create the single-instance lock.", L"Lenovo Charging",
            MB_OK | MB_ICONERROR);
        return 1;
    }
    if (GetLastError() == ERROR_ALREADY_EXISTS) {
        CloseHandle(g_mutex);
        return 0;
    }

    g_icons[0] = CreateModeIcon(ChargeMode::Normal);
    g_icons[1] = CreateModeIcon(ChargeMode::Rapid);
    g_icons[2] = CreateModeIcon(ChargeMode::Conservation);
    g_icons[3] = CreateModeIcon(ChargeMode::Unknown);

    g_taskbarCreatedMessage = RegisterWindowMessageW(L"TaskbarCreated");

    WNDCLASSEXW windowClass{};
    windowClass.cbSize = sizeof(windowClass);
    windowClass.hInstance = instance;
    windowClass.lpfnWndProc = WindowProc;
    windowClass.lpszClassName = kWindowClass;
    windowClass.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    if (RegisterClassExW(&windowClass) == 0) {
        MessageBoxW(nullptr, L"Unable to register the tray window.", L"Lenovo Charging",
            MB_OK | MB_ICONERROR);
        DestroyIcons();
        ReleaseMutex(g_mutex);
        CloseHandle(g_mutex);
        return 1;
    }

    g_window = CreateWindowExW(
        WS_EX_TOOLWINDOW,
        kWindowClass,
        L"Lenovo IdeaPad Charging",
        WS_OVERLAPPED,
        0, 0, 0, 0,
        nullptr,
        nullptr,
        instance,
        nullptr);
    if (g_window == nullptr) {
        MessageBoxW(nullptr, L"Unable to create the tray window.", L"Lenovo Charging",
            MB_OK | MB_ICONERROR);
        DestroyIcons();
        UnregisterClassW(kWindowClass, instance);
        ReleaseMutex(g_mutex);
        CloseHandle(g_mutex);
        return 1;
    }

    if (!AddTrayIcon()) {
        MessageBoxW(nullptr, L"Unable to add the charging icon to the system tray.",
            L"Lenovo Charging", MB_OK | MB_ICONERROR);
        DestroyWindow(g_window);
    } else {
        if (!StartWorker(WorkKind::Startup, ChargeMode::Unknown)) {
            UpdateTrayIcon();
        }
    }

    MSG message{};
    while (GetMessageW(&message, nullptr, 0, 0) > 0) {
        TranslateMessage(&message);
        DispatchMessageW(&message);
    }

    FinishWorker();
    DestroyIcons();
    UnregisterClassW(kWindowClass, instance);
    ReleaseMutex(g_mutex);
    CloseHandle(g_mutex);
    return static_cast<int>(message.wParam);
}
