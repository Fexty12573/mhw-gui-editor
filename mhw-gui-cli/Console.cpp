#include "pch.h"
#include "Console.h"

#include <spdlog/sinks/stdout_color_sinks.h>

// The shared code (HrException, ...) logs through Console. The editor's implementation opens a console window, the command
// line tool logs to stderr instead, stdout belongs to the result of the command.

std::shared_ptr<Console> Console::m_instance = std::make_shared<Console>();

const std::shared_ptr<Console>& Console::get() {
    return m_instance;
}

void Console::initialize() {
    m_logger = spdlog::stderr_color_mt("mhw-gui-cli");
    m_logger->set_pattern("%^%l%$: %v");
    spdlog::set_default_logger(m_logger);
}

void Console::shutdown() {
    m_logger.reset();
    spdlog::drop("mhw-gui-cli");
}
