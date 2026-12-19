#include "file_conflicts.h"

static std::shared_future<FileConflicts::Report> conflictScan;
static uint64_t conflictScanId = 0;
static std::string conflictProfile;

static int StartOverrideScan(void* L) {
    return Safe(L,[&]{
        std::string profile(String(L,1));
        if (conflictScan.valid() && conflictScan.wait_for(std::chrono::seconds(0)) != std::future_status::ready) {
            if (profile != conflictProfile) throw std::runtime_error("A scan for another profile is in progress.");
        } else {
            auto enabled = Json::parse(profile);
            if (!enabled.is_array()) throw std::runtime_error("Expected enabled mod folders and names.");
            auto data = std::filesystem::path(RuntimeModule::ModulePath(nullptr)).parent_path().parent_path()/"Data";
            conflictScan = std::async(std::launch::async,FileConflicts::Scan,blueprintModsDirectory,data,std::move(enabled)).share();
            conflictProfile = std::move(profile);
            ++conflictScanId;
        }
        PushInt(L,conflictScanId);
        return 1;
    });
}

static int ReadOverrideScan(void* L) {
    return Safe(L,[&]{
        if (!conflictScan.valid() || Integer(L,1)!=conflictScanId) throw std::runtime_error("Scan was replaced. Scan again.");
        auto page=Integer(L,2);
        if (conflictScan.wait_for(std::chrono::seconds(0))!=std::future_status::ready) {
            PushNil(L);
            return 1;
        }
        const auto& report=conflictScan.get();
        constexpr size_t perPage=32;
        const size_t pages=std::max<size_t>(1,(report.rows.size()+perPage-1)/perPage);
        if (page>pages) throw std::runtime_error("Invalid report page.");
        Json rows=Json::array();
        for (size_t i=(page-1)*perPage;i<std::min<size_t>(page*perPage,report.rows.size());++i) {
            const auto& [path,ids,winner]=report.rows[i];
            std::vector<std::string> names;
            for (auto id:ids) names.push_back(report.labels.at(id));
            std::sort(names.begin(),names.end());
            rows.push_back({{"path",path},{"mods",names},{"expectedWinner",winner}});
        }
        Json result={{"total",report.rows.size()},{"pages",pages},{"packages",report.packages},
            {"skipped",report.skipped},{"rows",std::move(rows)}};
        PushText(L,result.dump());
        return 1;
    });
}
