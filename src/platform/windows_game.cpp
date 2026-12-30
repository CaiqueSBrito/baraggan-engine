// Entrada do jogo exportado. Não depende de Python, PATH nem do diretório de trabalho.
#include <windows.h>
#include <filesystem>
#include <string>

int WINAPI wWinMain(HINSTANCE, HINSTANCE, PWSTR arguments, int) {
    std::wstring exe(32768, L'\0');
    const DWORD length = GetModuleFileNameW(nullptr, exe.data(), DWORD(exe.size()));
    if (!length || length == exe.size()) return 1;
    exe.resize(length);
    const auto base = std::filesystem::path(exe).parent_path();
    const auto motor = base / L"motor/vigilia-engine.exe";
    auto line = L"\"" + motor.wstring() + L"\" --jogo \"" + (base / L"dados/jogo.json").wstring() + L"\" " + arguments;
    const auto module = base / L"motor/modulo.dll";
    if (std::filesystem::is_regular_file(module))
        line += L" --modulo \"" + module.wstring() + L"\"";
    STARTUPINFOW info{};
    info.cb = sizeof(info);
    PROCESS_INFORMATION child{};
    if (!CreateProcessW(motor.c_str(), line.data(), nullptr, nullptr, FALSE, 0, nullptr, base.c_str(), &info, &child)) {
        MessageBoxW(nullptr, L"Não foi possível iniciar o jogo. Confira a pasta motor.", L"Baraggan Engine", MB_ICONERROR);
        return 1;
    }
    CloseHandle(child.hThread);
    WaitForSingleObject(child.hProcess, INFINITE);
    DWORD code = 1;
    GetExitCodeProcess(child.hProcess, &code);
    CloseHandle(child.hProcess);
    return int(code);
}
