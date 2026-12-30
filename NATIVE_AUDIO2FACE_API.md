# Native Audio2Face API

`Mazzle_BG3_Audio2Face.dll` registers `Ext.Audio2Face` in the client Lua VM before mod bootstrap. The plugin requires NativeModLoader, SE native API 1.0 (introduced in commit `43ee0399`), and supported Lua binding instructions. Bindings are installed through the native client `Loading` notification and recreated after Lua resets. Its shared calibration worker starts at the first client Lua binding and persists across Lua resets. The DLL is process-lifetime; install updates before restarting BG3.

| Function | Contract |
|---|---|
| `StartOverrideScan(enabledModsJson)` | Starts a background file-overlap scan. Pass a JSON array of objects with folder and name fields. Returns a scan ID or nil and an error. An identical in-flight request shares the scan. A new scan replaces the previous completed result. |
| `ReadOverrideScan(id, page)` | Reads a one-based page. Returns nil while pending, nil and an error on failure, or JSON with total, pages, packages, skipped archive diagnostics and up to 32 rows containing path, mods and expectedWinner. Pass the enabled modules in load order. A deployed loose copy takes precedence, otherwise the highest PAK priority for that path wins. Equal priorities use the latest enabled module, with unresolved ties reported explicitly. Compares enabled mod PAKs and attributable deployed loose files by relative path. |
| `BlueprintOwners(enabledFoldersJson)` | Starts one background scan of installed BG3 mod PAK indexes per process. Returns nil while pending, a JSON array of matching enabled module folders when ready, or nil and an error on failure. Matches the shared Characters_Common.lsbc path case-insensitively. |
| `Status()` | JSON string containing shared `state` (`starting`, `ready`, `failed`), `warmup_ms`, queued/outstanding counts, the capability flag `registered_skeleton=true` and failure `detail`. |
| `Prepare(meshGr2Bytes, skeletonGr2Bytes)` | Copies two required binary Lua strings (104 bytes–32 MiB each) into the worker queue. The head mesh supplies geometry and named skin weights. Its registered SkeletonBank GR2 supplies the hierarchy and bind transforms. The embedded rig is never used for calibration. Returns an integer ID, or `nil, error`. At most eight requests may be outstanding. Requires a supported humanoid head skeleton or the experimental Dragonborn mapping. |
| `Poll(id)` | Returns JSON with matching `id` and `state`. A ready response includes `profile`, `cache_hit`, `worker_ms`, `decode_ms`, `fit_ms`, `cache_bytes`, `cache_key`, `model_sha256` and `skeleton_sha256`. Both hashes are also in the profile. Failed responses include `detail`. Terminal replies are consumed once. Unknown/cancelled IDs return `missing`. |
| `Cancel(id)` | Discards queued work and its reply. An active calculation may finish its reusable cache entry, but its result will not be delivered. |
| `Hash(binaryString)` | Returns lowercase SHA-256; useful for verifying binary transfer from SE. |
| `InferenceStatus()` | Returns JSON with the statically linked ONNX Runtime version and compiled providers. This reports provider availability; it does not run an Audio2Face model. The `directml_queue` field reports `uninitialized` before session creation, `compute` for the Vulkan compute queue, or `default` for the standard DirectML provider. After adapter selection, `gpu_index`, `gpu_name`, and `gpu_selection` identify the DXGI adapter and selection method. |

The Script Extender resolver validates the required Lua bindings, their instruction patterns and call relationships, without patching the client initialization slot; no version-number or DLL-hash allowlist is used. Missing or ambiguous bindings reject initialization before calibration/inference workers start. PDBs are used only as offline test oracles, never at runtime.

`NativeMods/Mazzle_BG3_Audio2Face.dll` is the complete plugin. Its exported `Init()` schedules internal initialization at `SDL_Init`, before client mod bootstrap, rather than creating workers or resolving SE during early NativeModLoader initialization. The one-shot callback preserves SDL arguments/results and restores only its own import hook. No loader DLL, private implementation `.bin` or shared coordinator is used. DirectML and the supporting D3D12, DXGI, Cabinet, SetupAPI, DbgHelp and MSVCP140_1 imports are delay-loaded on first use. These dependencies must remain available at runtime; static ONNX linkage does not remove them. Model assets remain under `NativeMods/MazzleAudio2Face`. Install the DLL with BG3 closed. Native diagnostics remain in `Script Extender/MazzleNativeAudio2Face.log`.

MazzleLib consumers should normally call `ML_FaceAutoAdapter.Prepare` and `WarmupStatus` instead. That wrapper resolves the active head model and its registered skeleton through BG3, polls on the client thread, validates the result, and registers it against the current actor visual and blueprint identity. Native threads never call SE or access game entities.

The `MazzleAudio2Face` directory contains `canonical.a2fbin`, `DirectML.dll`, and dependency notices. The canonical asset must match the compiled calibration identity. Compressed caches live in LocalAppData under `Larian Studios/Baldur's Gate 3/Script Extender/Mazzle_Lib/ScriptExtender/audio2face/native-cache`. Cache keys include SHA-256 hashes of both GR2 files, the canonical data identity and the native calibration revision. Mesh-only entries are ignored. Changing either file requires a new fit. Corrupt entries are recomputed. A successful fit remains usable if saving its cache fails; `cache_warning` reports that failure.

Native adapter profiles with `algorithm = "native-head-auto-v3"` retain model-space metre translations in `tongue_controls[channel][bone]` and add model-space rotation vectors in radians in `tongue_rotations[channel][bone]`. Blend each set by the tongue channel weights, exponentiate the summed rotation vector, and convert both to the bone-local bind basis before applying them. These are pre-jaw deformations; the jaw parent acts once. The four named tongue bones must be direct jaw children. The revision changes the compressed cache identity, so v2 translation-only fits are not reused by the new calibrator.

`CreateDirectMLSession(modelPath)` is the native C++ session factory. It uses sequential execution, disables memory patterns, selects a DirectML adapter once per process, and permits ONNX Runtime to assign supporting operators to CPU. In BG3, the plugin matches process 3D time to hardware adapters by LUID. If unavailable, it uses process GPU memory usage, then Windows high-performance preference or the first compatible adapter. Both queue paths use the same DXGI index. Standalone tools retain index zero. The calibration API uses the CPU skeletal solver. Neural inference runs in a separate native worker; audio playback remains owned by BG3 or the existing TTS Hub.

Experimental Dragonborn profiles use `algorithm = "native-head-dragonborn-v1"`, `tongue_enabled = false`, and `bone_targets[canonicalName] = actualSkeletonName`. Calibration uses the mapped bind positions and deduplicates physical actuators; repeated anatomical anchors do not cause duplicate bone writes. `bones`, `controls`, `binds` and rigid compensation retain canonical keys. Tongue controls are empty, and lower-teeth/tongue bindings are absent. Consumers must select the matching Dragonborn blueprint branch; renaming profile keys alone is insufficient. Dragonborn cache envelopes include a mapping identity derived from the anatomical aliases and solver contract; a missing or changed identity forces a refit. The existing humanoid algorithm and cache identity are unchanged. This experimental mapping does not establish visual quality for every Dragonborn head.


## Inference API

| Function | Contract |
|---|---|
| `InferenceState()` | JSON readiness, warmup duration, queue/outstanding counts and failure detail. The shared DirectML model warms during plugin startup. DirectML session and run failures include the device removal reason when available, process-local GPU usage and budget, and the original error in the failure detail. Memory pressure is an estimate based on the local budget. |
| `Infer(audioBytes)` | Submit WAV PCM16/float32, Ogg Vorbis, or supported BG3 Wwise Vorbis WEM bytes (up to 32 MiB). Returns a request ID, or `nil, error`. Analysis decodes/downmixes/resamples to mono 16 kHz without playing sound. |
| `InferFile(absolutePath)` | Submit a rendered audio file owned and retained by the existing TTS player. Same result contract as `Infer`. |
| `InferStream(sourceJSON)` | Submit `{path, identity}` for a growing mono 48 kHz PCM16 source. Its atomic `path + '.json'` sidecar contains the matching identity, committed sample count `samples`, and `finished` boolean. The source must remain available until completion/cancellation. |
| `PollInference(id)` | JSON `preparing`, `streaming`, `ready`, `failed`, or `missing`. All recording and streaming replies contain at most 32 previously undelivered frames per poll; append them in timestamp order and update timeline metadata in place. Keep polling while `streaming`, including after synthesis finishes: `ready` is delivered only with the final pending batch (which may be empty) and consumes the terminal reply. Recordings publish their exact decoded duration from the first batch; completion of decoding does not mean inference is complete. |
| `PollInferenceCompact(id)` | Same ownership, terminal states and 32-frame limit as `PollInference`; numeric serialization runs on the worker. `timeline.packed=true` identifies frames encoded as 83-number arrays: time at index 1; 67 weights at 2�68; jaw XYZW at 69�72; jaw translation at 73�75; left-eye XYZW at 76�79; right-eye XYZW at 80�83 (Lua indexing). Consume directly or expand before using a legacy frame reader. Empty nonterminal replies may omit `timeline`; retain existing metadata. |
| `CancelInference(id)` | Discard queued work/replies and signal active work to stop between network windows. No audio is started or stopped by this API. |

At most four inference jobs may be outstanding; decoded duration is limited to ten minutes. Jobs and replies are invalidated on client Lua VM reinitialization. The worker never touches game entities or Lua. Callers must preserve utterance ownership while awaiting results and cancel abandoned requests.

Output is `ml-audio2face-v1`, with Claire calibration identity, 67 facial/tongue channels, explicit jaw/eye transforms, and 60 Hz timestamps. The model is Audio2Face-3D v3.2 with Claire identity, fixed seed-42 diffusion noise, zero emotion input, and the previously validated postprocessing configuration. The deployed graph folds fixed-noise geometry operations and returns latent skin/tongue outputs plus explicit jaw/eye values; precomputed linear projections feed the same constrained solver, with separate upper/lower temporal filters. Selected audio-encoder operations use FP16; feature extraction, normalization, softmax, recurrent/facial-output stages and the control solver retain higher precision. This is algebraic reduction and mixed precision, not PCA or a distilled network. `inference-data.bin` must have format `ml-a2f-projected-v1` and match the folded graph; the old full-geometry asset is rejected. `noise.bin` is no longer a runtime input. `partial=true` denotes unfinished inference. Growing PCM streams use a provisional ten-minute duration until EOS; recordings have exact sample count/duration in every batch. `audio_sha256` identifies the analyzed float32 16 kHz PCM; partial timelines use a zero placeholder until finalization. Do not interpret it as a WEM/WAV container hash.

The streaming caller must wait for an initial motion buffer before starting audio, keep appending inference frames, and stop on inference failure/underrun beyond its allowed lookahead. MazzleLib owns those gates. Supporting ONNX nodes may run on CPU; DirectML handles the main network computation. No audio output API is present in the plugin.

## Client dialogue timeline

When the timeline landmarks resolve, the DX11 and Vulkan clients expose `Ext.ClientTimeline`.

- `GetPhaseState(dialogueInstanceId)` returns `"playing"` or `"held"` with an opaque visit token and a boolean indicating whether this visit accepts an early end. A read-only visit can reach its authored hold naturally. It returns nil when the active phase or replicated occurrence is unavailable. Keep the token with the selected answer. It identifies one occurrence of a phase in this client session.
- `RequestPhaseEnd(dialogueInstanceId, visit)` requests native completion of the current cinematic take. It returns `"queued"` for an accepted or already pending request, `"held"` for an already held visit, or `"stale"` if that visit is no longer eligible. Confirm `"held"` with the same token before starting response audio.
- Completion can append a local playback record. BG3 retains ownership of the authored framing. The caller still owns answer-page validation and submission. Discard outstanding tokens on session change or Lua reset.

## Facial authoring worker (client)

From version 1.3.0, the Audio2Face DLL includes both exporters. No separate Authoring installation is required. The client supplies a fresh job ID consisting of exactly 32 lowercase hexadecimal characters. All three functions take this ID as their only argument. The native API accepts no executable names, paths or extra process arguments.

- `Ext.Audio2Face.StartBake(jobId)` starts a native background job inside the DLL and returns `"running"`. A second launch while the worker is active fails. On a binding error the result is `nil, detail`.
- `Ext.Audio2Face.BakeStatus(jobId)` returns `"running"`, `"finished"`, `"cancelled"`, `"failed:<exit code>"` or `"missing"`. This describes job lifetime. Use the job status file for progress and publication results.
- `Ext.Audio2Face.CancelBake(jobId)` signals cooperative cancellation for the matching active job and returns no values. Client unload also signals cancellation. A publication already in progress can finish.

MazzleLib owns the capture session. The exporter exchanges files with the worker under `Mazzle_Lib/ScriptExtender/audio2face/bake/<jobId>/` in Script Extender storage. Call `StartBake` first. Only after success, create `lease.txt` before transferring assets and refresh it with a changing value each second. The worker detects disconnection after 30 seconds. Each command includes the same job ID in `job`. Send `scan.json` last, after all inputs are ready. On transfer failure, call `CancelBake`. Poll `revision.txt` and load `status.json` on a new revision and at job completion. Accept only the matching job and an increasing `seq`. After job completion and a terminal status, write the job ID to `ack.txt` to allow cleanup on the next launch.

For a pose, send `action="pose"`, `name`, `parts` (`body`, `face` or `both`), `append`, `ground`, `rigs` (Body and Face UUIDs) and `assets` (SHA-256 hashes keyed by Body, Face, BodyRig and FaceRig). When the worker reports `pose_ready`, retire Cancel and send `commit.json` with `job` and `confirmed=true` on the next tick only if still active. Stage each asset as `<key>.bin`. Omit FaceRig.bin when it is identical to Face.bin. The ordered `models` array in `pose.json` supplies `name` and `part` for each corresponding entry in `palettes` from `ReadPose`. Append requires the same track selection, grounding and skeletons, and the original GR2 files and matching `.pose.json` in `Mazzle_Lib/Animations`.

To list editable projects, send `action="projects"` and a `modules` array of `folder` and `module` UUID pairs in `scan.json`. The terminal status returns `projects` with verified source links. Start a fresh job for the selected project. For facial baking, include `folder` and `module` (UUID) in `scan.json`.

- On `select`, write `select.json`. Set `scope` to `recording` (scene, speaker, code), `pair` (scene, speaker), `dialogue` (scene), `actor` (speaker), or `mod` (no filter). Use identifiers from the returned rows. Set `mode` to `changed`, `missing`, or `rebuild`. To request undo instead, supply `undo=true` when offered.
- On each `head`, validate the requested source against the selection. A request with `skeleton` requires the selected head’s registered skeleton UUID and the corresponding skeleton GR2 bytes. Otherwise send the head mesh. Each file uses its own token. Both hashes participate in clip reuse. Write `head<token>.bin` and `model<token>.json` with the byte hash in `hash`. Echo the numeric string token in both filenames. If the requested file is unavailable, send the JSON without a hash.
- On `summary`, display `counts` and `notes`. Send `begin.json` with `confirmed=true` only when the artist chooses to bake and pending is positive. Otherwise cancel the session. Repeating a matching batch can reuse verified clips from interrupted work.
- On `review`, show files and notes. Send `publish.json` with `confirmed=true` only after the artist confirms publication or undo. Terminal states are `done`, `failed` and `cancelled`. Use a new job for each scan.

## Client pose snapshots

`Ext.Audio2Face.ReadPose(binding1, ...)` takes 1–64 live `MeshBinding` objects from the current client visual. For a Photo Mode character, follow the owner's `HasDummy.Entity` to the displayed copy. Pass each selected `VisualObjectDesc.Renderable.Mesh` in the same call. Keep the corresponding renderable model IDs, mesh names and source files in that order.

```lua
local raw, err = Ext.Audio2Face.ReadPose(body.Mesh, head.Mesh)
if not raw then return nil, err end
local palettes = Ext.Json.Parse(raw)
```

The result is a JSON array in argument order. An empty array for one mesh indicates no evaluated palette. Each populated palette contains one 12-number matrix per mesh bone binding. Reshape each into three rows of four and append the homogeneous row (0, 0, 0, 1). Recover the current bone matrix by multiplying by the inverse of that bone's inverse bind matrix. For each child, multiply by the inverse of the current parent matrix on the left. Use the matching GR2 mesh's BoneBindings order. Skeleton order can differ.

This call copies the available rendered pose synchronously. It neither advances animation nor retains game references. A palette may reflect the preceding rendered frame. Only bones represented in the supplied meshes are available. The reader supports BG3 4.1.1.7631656 (DX11 and Vulkan) and up to 4,096 matrices per mesh and 16,384 total. Unsupported builds, unavailable data on all meshes, invalid counts and non-finite matrices return nil and an error. Script Extender rejects wrong or expired object references as Lua errors.

## Optional native diagnostics

Client Lua can check for `Ext.Audio2Face.Diagnostics` and call it with no arguments.
It returns a JSON string or `nil, error`. Earlier releases omit this method.
Read it when opening a support report. It does not start a model or request audio.

Schema 1 includes `schema`, `version`, `se_target` and `state`. The state describes inference. Calibration has independent
`calibration_state` and optional `calibration_failure` fields. A recovered
compute queue retry does not count as an inference failure.

After device selection, `gpu_index`, `gpu_name`, `gpu_selection` and
`gpu_luid` are available when known. Compare only the 16-digit hexadecimal LUID
within the same Windows session. Backend device indices are unrelated.

The optional `last_failure` object is historical across retries and Lua resets.
It includes `stage`, `code`, `age_ms` and `restart_required` at the time of failure.
An optional `asset` identifies a package file. Missing fields mean unknown.
No line text, voice paths or raw driver messages are included.
When available, `used_bytes` and `budget_bytes` describe local GPU memory for the
process at failure. `pressure` indicates usage at or above 95% of that budget.
Pressure alone does not establish the cause of a device failure.
`commit_free_bytes` reports available commit at failure.
DirectML can also supply `device_reason` as a hexadecimal HRESULT and
`before_used_bytes`, `before_budget_bytes`, `before_pressure` from just before startup.
The calibration record uses the same failure format.
