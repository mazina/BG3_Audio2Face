#pragma once
#include <algorithm>
#include <map>
#include <vector>

namespace FileConflicts {
namespace fs = std::filesystem;

struct ByName {
    bool operator()(const std::wstring& a, const std::wstring& b) const {
        return CompareStringOrdinal(a.data(), int(a.size()), b.data(), int(b.size()), TRUE) == CSTR_LESS_THAN;
    }
};
using Names = std::map<std::wstring,std::string,ByName>;
using DirectoryOwners = std::map<std::wstring,int,ByName>;
struct Candidate { int id; uint8_t priority; };
using Index = std::map<std::wstring,std::vector<Candidate>,ByName>;

inline std::string Utf8(const fs::path& path) {
    auto bytes = path.generic_u8string();
    return {bytes.begin(),bytes.end()};
}

inline bool RelativeFile(const fs::path& path) {
    if (path.empty() || path.has_root_path() || path.native().find(L':') != std::wstring::npos) return false;
    for (auto& component : path)
        if (component == L"." || component == L".." || component.empty()) return false;
    return true;
}

struct Row {
    std::string path;
    std::vector<int> providers;
    std::string expectedWinner;
};

struct Report {
    std::vector<Row> rows;
    std::vector<std::string> labels, skipped;
    unsigned packages = 0;
};

inline Report Scan(fs::path mods, fs::path data, const Json& enabled) {
    Report report;
    Names active;
    std::map<std::wstring,size_t,ByName> loadOrder;
    std::vector<size_t> providerRanks;
    DirectoryOwners projects, namespaces;
    std::map<std::vector<std::wstring>,int> providerIds;
    auto provider = [&](const std::vector<std::wstring>& folders) {
        auto [it, added] = providerIds.emplace(folders,int(report.labels.size()));
        if (added) {
            size_t rank = 0;
            std::string label;
            for (const auto& f : folders) {
                if (!label.empty()) label += " / ";
                label += active.at(f);
                rank = std::max(rank,loadOrder.at(f));
            }
            report.labels.push_back(label);
            providerRanks.push_back(rank);
        }
        return it->second;
    };
    std::error_code ec;
    for (const auto& mod : enabled) {
        auto folder = fs::u8path(mod.at("folder").get<std::string>());
        if (!RelativeFile(folder) || folder.has_parent_path()) continue;
        active[folder.native()] = mod.at("name").get<std::string>();
        loadOrder[folder.native()] = loadOrder.size();
        const auto local = data / "Mods" / folder;
        if (!fs::is_regular_file(local / "meta.lsx",ec)) continue;
        int id = provider({folder.native()});
        for (const auto& prefix : {L"Mods",L"Public",L"Generated/Public"})
            namespaces[(fs::path(prefix)/folder).generic_wstring()] = id;
        auto real = fs::canonical(local,ec);
        if (!ec && !ByName{}(real.filename(),folder) && !ByName{}(folder,real.filename()) &&
            _wcsicmp(real.parent_path().filename().c_str(),L"Mods")==0 &&
            !fs::equivalent(real.parent_path().parent_path(),data,ec))
            projects[real.parent_path().parent_path().native()] = id;
    }
    Index index;
    for (const auto& entry : fs::directory_iterator(mods)) {
        if (_wcsicmp(entry.path().extension().c_str(),L".pak") || !entry.is_regular_file(ec)) continue;
        try {
            std::set<std::wstring,ByName> owners;
            std::vector<std::wstring> paths;
            const auto priority = BlueprintIndex::VisitEntries(entry.path(), [&](std::string_view name) {
                auto path = fs::u8path(name.begin(),name.end());
                if (!RelativeFile(path)) return;
                auto key = path.generic_wstring();
                paths.push_back(key);
                if (key.size()>14 && !_wcsnicmp(key.c_str(),L"Mods/",5) &&
                    !_wcsicmp(key.c_str()+key.size()-9,L"/meta.lsx")) {
                    auto found=active.find(key.substr(5,key.size()-14));
                    if (found!=active.end()) owners.insert(found->first);
                }
            });
            if (owners.empty()) continue;
            int id = provider({owners.begin(),owners.end()});
            ++report.packages;
            for (auto& path : paths) {
                // A module can ship several PAKs. Priority belongs to this path's PAK.
                auto& candidates = index[std::move(path)];
                auto found = std::find_if(candidates.begin(), candidates.end(),
                    [id](Candidate c) { return c.id == id; });
                if (found == candidates.end()) candidates.push_back({id,priority});
                else found->priority = std::max(found->priority,priority);
            }
        } catch (const std::exception& e) {
            report.skipped.push_back(Utf8(entry.path().filename())+" ("+e.what()+")");
        }
    }
    // A deployed loose path has only one physical file. Check PAK candidates against
    // that file's mod namespace or the project exposed through the game's junctions.
    std::map<std::wstring,bool,ByName> directories;
    for (auto& [name,candidates] : index) {
        fs::path rel(name);
        auto parent=rel.parent_path();
        auto [it,added]=directories.try_emplace(parent.native(),false);
        if (added) it->second=fs::is_directory(data/parent,ec);
        int loose = -1;
        bool hasLoose = it->second && fs::is_regular_file(data/rel,ec);
        if (hasLoose) {
            auto canonical=fs::canonical(data/rel,ec);
            if (!ec) {
                auto root=canonical;
                for (const auto& part:rel) root=root.parent_path();
                auto match=projects.find(root.native());
                if (match!=projects.end() && fs::equivalent(root/rel,canonical,ec)) loose=match->second;
            }
            if (loose<0) {
                auto ns=parent;
                while (!ns.empty()) {
                    auto match=namespaces.find(ns.generic_wstring());
                    if (match!=namespaces.end()) {loose=match->second;break;}
                    ns=ns.parent_path();
                }
            }
            if (loose>=0 && std::none_of(candidates.begin(), candidates.end(),
                    [loose](Candidate c) { return c.id == loose; })) candidates.push_back({loose,0});
        }
        if (candidates.size() < 2) continue;
        std::string winner;
        if (hasLoose) {
            winner = loose >= 0 ? report.labels[loose] : "Loose file (owner unknown)";
        } else {
            auto rank = [&](Candidate c) { return std::pair{c.priority,providerRanks[c.id]}; };
            auto best = *std::max_element(candidates.begin(), candidates.end(),
                [&](Candidate a, Candidate b) { return rank(a) < rank(b); });
            bool tied = std::any_of(candidates.begin(), candidates.end(), [&](Candidate c) {
                return c.id != best.id && rank(c) == rank(best);
            });
            winner = tied ? "Undetermined (shared load position)" : report.labels[best.id];
        }
        std::vector<int> ids;
        ids.reserve(candidates.size());
        for (auto candidate : candidates) ids.push_back(candidate.id);
        report.rows.push_back({Utf8(rel),std::move(ids),std::move(winner)});
    }
    return report;
}
}
