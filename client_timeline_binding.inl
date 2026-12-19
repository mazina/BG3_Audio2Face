static uint32_t TimelineDialog(void* L) {
    auto id = Integer(L, 1);
    if (id > INT32_MAX) throw std::runtime_error("Invalid dialogue instance");
    return static_cast<uint32_t>(id);
}

static int ReadPlayback(void* L) {
    return Safe(L, [&] {
        auto phase = ClientTimeline::Current(TimelineDialog(L));
        if (!phase) { PushNil(L); return 1; }
        PushText(L, phase->held ? "held" : "playing");
        PushText(L, phase->visit);
        PushInt(L, phase->record ? 1 : 0);
        return 3;
    });
}

static int CompletePlayback(void* L) {
    return Safe(L, [&] {
        auto phase = ClientTimeline::Current(TimelineDialog(L));
        if (!phase || !phase->record || phase->visit != String(L, 2)) PushText(L, "stale");
        else if (phase->held) PushText(L, "held");
        else PushText(L, ClientTimeline::RequestEnd(*phase));
        return 1;
    });
}

static void BindClientTimeline(void* state, void* L) {
    const auto& engine = ClientTimeline::Resolve();
    const char* renderer = GetModuleHandleW(nullptr) == GetModuleHandleW(L"bg3_dx11.exe") ? "DX11" : "Vulkan";
    if (!engine.error.empty()) {
        ReportStartup(std::string("ClientTimeline unavailable (") + renderer + "): " + engine.error);
        return;
    }
    // Read the replicated history through SE's typed ECS interface. Grouped
    // local takes and completion requests can append extra local records.
    auto result = Load(state, R"lua(
if Ext.ClientTimeline then return end
local native, api, pending = {}, {}, {}
local cachedGuid, cachedEntity
local function snapshot(id)
    local game = tostring(Ext.Utils.GetGameState())
    if game ~= 'Running' and game ~= 'Paused' then return end
    local sys = Ext.System.ClientTimeline
    local guid = sys.DialogIdToTimeline[id]
    if not guid or sys.SyncedTimelinePlayedNodesChanged[guid] ~= nil then return end
    local dataEntity = sys.TimelineData[guid]
    local data = dataEntity and dataEntity.TimelineData
    if not data or #data.Nodes == 0 then return end
    local control = cachedGuid == guid and cachedEntity and cachedEntity.SyncedTimelineControl
    if not control or control.Timeline ~= guid or control.DialogInstanceId ~= id then
        cachedEntity, cachedGuid, control = nil, nil, nil
        for _, entity in ipairs(Ext.Entity.GetAllEntitiesWithComponent('SyncedTimelineControl')) do
            local candidate = entity.SyncedTimelineControl
            if candidate and candidate.Timeline == guid and candidate.DialogInstanceId == id then
                cachedEntity, cachedGuid, control = entity, guid, candidate
                break
            end
        end
    end
    if not control then return end
    local occurrence = #control.Nodes
    if occurrence == 0 then return end
    local state, phase, activeRecord = native.Read(id)
    if not state or not phase then return end
    -- A nested dialogue can return to an unvoiced menu. Its replicated tail
    -- then differs from the still-visible local shot. Only observe that shot.
    local canEnd = activeRecord == 1 and control.Nodes[occurrence].NodeId == data.Nodes[#data.Nodes].NodeId
    return state, phase .. '/' .. tostring(cachedEntity) .. '/' .. occurrence, canEnd and phase or nil, guid
end
function api.GetPhaseState(id)
    local state, visit, phase = snapshot(id)
    if state then return state, visit, phase ~= nil end
end
function api.RequestPhaseEnd(id, expected)
    local state, visit, phase, guid = snapshot(id)
    if not visit or visit ~= expected then return 'stale' end
    if state == 'held' then return 'held' end
    if not phase then return 'stale' end
    for instance, request in pairs(pending) do
        if Ext.System.ClientTimeline.DialogIdToTimeline[instance] ~= request.guid then pending[instance] = nil end
    end
    if pending[id] and pending[id].visit == visit then return 'queued' end
    local result = native.Complete(id, phase)
    if result == 'queued' then pending[id] = {guid=guid, visit=visit} end
    return result
end
rawset(Ext, 'ClientTimeline', api)
return native
)lua");
    if (result.hasValue && result.value == 1) {
        Bind(L, "Read", ReadPlayback);
        Bind(L, "Complete", CompletePlayback);
        ReportStartup(std::string("ClientTimeline ready (") + renderer + ")");
    }
}
