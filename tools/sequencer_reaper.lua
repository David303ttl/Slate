-- SPDX-FileCopyrightText: 2026 Pawel Marczak
-- SPDX-License-Identifier: GPL-3.0-only
local r = reaper
local project = r.EnumProjects(-1, "")
local directory = assert(os.getenv("SLATE_REAPER_OUTPUT"), "Slate output directory is unavailable") .. "/"
local audio_directory = assert(os.getenv("SLATE_REAPER_AUDIO"), "Slate audio directory is unavailable")
local command_path, reply_path = directory .. "command", directory .. "reply"
local quit_command, record_command, stop_and_save_command = 40004, 1013, 40667
local connected_parameter = 1
-- The ASIO driver of the REAPER profile; empty for Dummy Audio.
local audio_device = os.getenv("SLATE_REAPER_DEVICE") or ""
local connect_timeout_seconds = 8
local midi_track
local record_tracks = {}
local recording = false
-- A controller that sends nothing for this long is gone; a recording waits for its stop instead.
local idle_seconds = 120
local idle_deadline = r.time_precise() + idle_seconds

local function reply(message)
    local file = assert(io.open(reply_path .. ".tmp", "w"))
    file:write(message, "\n")
    file:close()
    assert(os.rename(reply_path .. ".tmp", reply_path))
end

local function read_command()
    local file = io.open(command_path, "r")
    if not file then return nil end
    local row = file:read("*l")
    file:close()
    assert(os.remove(command_path))
    return row
end

local function fail(reason)
    for _, capture in ipairs(record_tracks) do r.SetMediaTrackInfo_Value(capture.track, "I_RECARM", 0) end
    r.OnStopButtonEx(project)
    reply("error " .. tostring(reason))
    r.defer(function() r.Main_OnCommand(quit_command, 0) end)
end

local function track_by_name(name)
    local result
    for index = 0, r.CountTracks(project) - 1 do
        local track = r.GetTrack(project, index)
        local ok, value = r.GetSetMediaTrackInfo_String(track, "P_NAME", "", false)
        if ok and value == name then
            assert(result == nil, "duplicate track " .. name)
            result = track
        end
    end
    return assert(result, "missing track " .. name)
end

local function require_audio_device()
    local function info(key) return select(2, r.GetAudioDeviceInfo(key, "")) end
    assert(audio_device == "" or (info("MODE") == "ASIO" and info("IDENT_OUT"):find(audio_device, 1, true)),
           "expected " .. audio_device .. ", found " .. info("MODE") .. " " .. info("IDENT_OUT"))
    assert(r.Audio_IsRunning() and tonumber(info("SRATE")) == 48000, "expected a running 48 kHz REAPER audio device")
end

local function initialize()
    midi_track = track_by_name("Slate USB MIDI")
    local capture_track = track_by_name("Slate Capture VST3")
    record_tracks[1] = {track = capture_track, name = "audio"}
    r.SetMediaTrackInfo_Value(midi_track, "B_MUTE", 1)
    for index = 0, r.CountTrackMediaItems(midi_track) - 1 do
        r.SetMediaItemInfo_Value(r.GetTrackMediaItem(midi_track, index), "B_MUTE", 1)
    end
    assert(r.TrackFX_GetCount(capture_track) == 1, "expected one Slate Capture effect")
    local ok, effect = r.TrackFX_GetFXName(capture_track, 0, "")
    assert(ok and effect:find("Slate Capture", 1, true), "Slate Capture effect is unavailable")
    require_audio_device()
    for _, capture in ipairs(record_tracks) do
        r.SetMediaTrackInfo_Value(capture.track, "I_RECMON", 0)
        r.SetMediaTrackInfo_Value(capture.track, "I_RECARM", 0)
    end
    r.GetSetRepeatEx(project, 0)
    r.GetSet_LoopTimeRange2(project, true, false, 0, 0, false)
    r.GetSetProjectInfo_String(project, "RECORD_PATH", audio_directory, true)
    assert(r.kbd_getTextFromCmd(stop_and_save_command, 0):lower():match("stop.*save all recorded"))
    reply("ready " .. r.GetAppVersion())
end

local function connected()
    for _, capture in ipairs(record_tracks) do
        if r.TrackFX_GetParam(capture.track, 0, connected_parameter) < 0.5 then return false end
    end
    return true
end

local function start_recording(label)
    r.SetEditCurPos2(project, 0, false, false)
    for _, capture in ipairs(record_tracks) do
        capture.items = r.CountTrackMediaItems(capture.track)
        r.SetMediaTrackInfo_Value(capture.track, "I_RECARM", 1)
    end
    r.Main_OnCommandEx(record_command, 0, project)
    recording = true
    reply("recording " .. label)
end

local function stop_recording()
    assert(recording, "capture is not recording")
    r.Main_OnCommandEx(stop_and_save_command, 0, project)
    recording = false
    assert(connected(), "Slate Capture lost the USB stream")
    local files = {}
    for _, capture in ipairs(record_tracks) do
        local track = capture.track
        r.SetMediaTrackInfo_Value(track, "I_RECARM", 0)
        assert(r.CountTrackMediaItems(track) == capture.items + 1, "missing recorded take")
        local item = r.GetTrackMediaItem(track, capture.items)
        local take = assert(r.GetActiveTake(item), "missing recorded take source")
        local path = r.GetMediaSourceFileName(r.GetMediaItemTake_Source(take), "")
        local origin = r.GetMediaItemInfo_Value(item, "D_POSITION") -
                       r.GetMediaItemTakeInfo_Value(take, "D_STARTOFFS")
        r.DeleteTrackMediaItem(track, item)
        files[#files + 1] = string.format("%s %.9f %s", capture.name, origin, path)
    end
    reply(table.concat(files, "\n"))
end

local tick
local function record_when_connected(label, deadline)
    local ok, reason = pcall(function()
        if connected() then
            start_recording(label)
            r.defer(tick)
        else
            assert(r.time_precise() < deadline, "Slate Capture has no USB stream")
            r.defer(function() record_when_connected(label, deadline) end)
        end
    end)
    if not ok then fail(reason) end
end

tick = function()
    local row = read_command()
    if not row then
        if not recording and r.time_precise() >= idle_deadline then return fail("command timed out") end
        return r.defer(tick)
    end
    local ok, reason = pcall(function()
        if row == "quit" then
            assert(not recording, "cannot quit while recording")
            return r.defer(function() r.Main_OnCommand(quit_command, 0) end)
        end
        idle_deadline = r.time_precise() + idle_seconds
        if row == "capture" then
            local track = record_tracks[1].track
            local values = {}
            for index = 2, 7 do
                local _, text = r.TrackFX_GetFormattedParamValue(track, 0, index, "")
                values[#values + 1] = (text:gsub("[^%d%.%-]", ""))
            end
            reply("capture " .. table.concat(values, " "))
            return r.defer(tick)
        end
        if row == "connected" then
            reply("connected " .. (connected() and "1" or "0"))
            return r.defer(tick)
        end
        if row == "audio stop" or row == "audio start" then
            assert(not recording, "cannot switch the audio device while recording")
            if row == "audio stop" then
                r.Audio_Quit()
            else
                r.Audio_Init()
                require_audio_device()
            end
            reply(row)
            return r.defer(tick)
        end
        if row == "clock" then
            reply(string.format("clock %.9f %.9f %.9f", r.time_precise(), r.GetPlayPosition2Ex(project),
                                r.GetPlayPositionEx(project)))
            return r.defer(tick)
        end
        if row == "stop" then
            stop_recording()
            return r.defer(tick)
        end
        assert(not recording, "capture is already recording")
        local label = assert(row:match("^record ([%w_-]+)$"), "unknown command")
        record_when_connected(label, r.time_precise() + connect_timeout_seconds)
    end)
    if not ok then fail(reason) end
end

local ok, reason = pcall(initialize)
if ok then r.defer(tick) else fail(reason) end
