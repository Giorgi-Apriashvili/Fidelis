#include "gui_app.hpp"
#include "fidelis/core/hardware_check.hpp"
#include "fidelis/core/update.hpp"

#include <windows.h>
#include <objbase.h>
#include <shellapi.h>

#include <filesystem>
#include <vector>

int WINAPI WinMain(HINSTANCE hInst, HINSTANCE, LPSTR, int nCmdShow) {
  fidelis::core::verify_cpu_or_exit();
  SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
  fidelis::core::update::clean_up_at_start();

  const HRESULT hr_com = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);

  std::vector<std::filesystem::path> initial_files;
  int argc = 0;
  if (LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc)) {
    for (int i = 1; i < argc; ++i) {
      if (argv[i] && argv[i][0] != L'\0') initial_files.emplace_back(argv[i]);
    }
    LocalFree(argv);
  }

  int rc = 1;
  {
    fidelis::gui::GuiApp app;
    if (app.init_window(hInst, nCmdShow, initial_files)) {
      rc = app.run_message_loop();
    }
  }

  if (SUCCEEDED(hr_com)) CoUninitialize();
  return rc;
}
