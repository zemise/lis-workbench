#pragma once

#include "search_core.h"
#include "search_text.h"

inline bool can_query_lis_history(const search::ReportRow& report) {
    return report.patient_type.find("住院") != std::string::npos &&
           !search::trim(report.reg_no).empty() && !search::trim(report.rep_no).empty();
}

#ifdef _WIN32
#include "module_registry.h"

void show_regular_lis_history(HWND owner, const ModuleContext& ctx,
                              const std::string& connection, const search::ReportRow& report);
#endif
