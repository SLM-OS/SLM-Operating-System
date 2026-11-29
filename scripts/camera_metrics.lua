-- camera_metrics.lua — IMX219 capture-path metrics as greppable rows (#1235).
--
-- Prints one `metrics <kind> key=value ...` line per measurement so a
-- run can be compared across boot paths and builds with grep:
--
--   1. Capture reliability: N back-to-back captures in one session, and
--      with "reopen" a session close/re-open and REOPEN_N more. Per capture:
--      capture_status, err_data, notify_bits, frame_id, sof_ts, eof_ts
--      (ns), wall time. Per phase: success count, status histogram,
--      frame_id monotonic, SOF->EOF interval mean/stddev, mean wall time.
--   2. Per-Bayer-channel statistics (R, Gr, Gb, B; 10-bit samples) of
--      the captured frame, averaged over BAYER_FRAMES frames: mean,
--      variance, min, max, a 16-bin histogram (bin = sample >> 6), and
--      the stddev of the per-frame means across those frames.
--   3. Gain/exposure response over the camera_sweep.lua grid plus an
--      exposure series at fixed gain (A=232 D=0x0200, E=400/800/1600):
--      green mean and pixel range per trial (IMX219 only). Each setting
--      is written live to the streaming sensor; the first frame after
--      it is reported as first_green_mean and the second one is the
--      measurement, so the latch delay is visible.
--   4. MNIST on the current scene: argmax and the 10 logits.
--
-- The statistics are computed in C (slm.camera.bayer_stats, no lock
-- held, nothing printed per pixel); this script only aggregates.
--
-- Usage:  lua-admin /mnt/files/camera_metrics.lua [N] [camera-name] [reopen] [zeros]
--
--   N            back-to-back captures (default 20)
--   camera-name  "imx219-0" (default) or "mock" (QEMU / no sensor;
--                capture status and the gain sweep are reported as na)
--   reopen       also run the session close/re-open phase. Off by
--                default: each close/re-open leaks one RCE VI channel
--                (no CHANNEL_RELEASE yet, see imx219.h) and the pool
--                holds ~35 per power-cycle.
--   zeros        print where each Bayer frame's zero samples sit, per
--                channel (count, distinct rows, row and column range):
--                whole missing rows or a band point at VI / the packer,
--                scattered single pixels at the sensor.
--
-- Admin-only: the session reset, gain/exposure setters and MNIST
-- inference are admin bindings.
--
-- `metrics end` counts every capture the script made (camera.open,
-- cam:capture and the one inside preprocess_mnist).
--
-- After a run, the global `camera_metrics_result` holds the summary
-- numbers (used by the QEMU test).

local P = slm.print

local N = math.tointeger(tonumber(arg and arg[1])) or 20
local cam_name = (arg and arg[2]) or "imx219-0"
local is_imx = (cam_name == "imx219-0")
-- Optional flags after the camera name, in any order.
local flags = {}
for i = 3, (arg and #arg or 0) do flags[arg[i]] = true end
local do_reopen = flags.reopen == true
local do_zeros = flags.zeros == true
local REOPEN_N = 5
local BAYER_FRAMES = 10
local CH = { "R", "Gr", "Gb", "B" }

local result = { phases = {}, bayer = {}, sweep = {}, mnist = nil }
camera_metrics_result = result

-- Every capture the script makes, for the `metrics end` line.
local caps = { n = 0, ok = 0 }
local function count(ok)
    caps.n = caps.n + 1
    if ok then caps.ok = caps.ok + 1 end
end

local function fmt_opt(v)
    if v == nil then return "na" end
    return tostring(v)
end

-- Sample standard deviation from sums of deviations from a reference
-- value. The kernel Lua is LUA_32BITS (32-bit integers and floats), so
-- accumulating raw ~2.3e7 ns intervals and their squares would cancel
-- catastrophically; deviations from the first sample stay small.
local function stddev(dsum, dsumsq, n)
    if n < 2 then return 0.0 end
    local var = (dsumsq - dsum * dsum / n) / (n - 1)
    if var < 0 then var = 0 end
    return math.sqrt(var)
end

-- ------------------------------------------------------------------
-- 1. Capture reliability
-- ------------------------------------------------------------------
local function capture_once(cam, phase, i, ph)
    local t0 = slm.uptime_us()
    local fid = cam:capture()
    local wall = slm.uptime_us() - t0
    local ok = (fid ~= nil)
    count(ok)
    local cs = slm.camera.imx219_capture_status()
    local st = cs and cs.status or nil
    P(string.format("metrics capture phase=%s i=%d ok=%s capture_status=%s "
                    .. "err_data=%s notify_bits=%s frame_id=%s sof_ts=%s "
                    .. "eof_ts=%s wall_us=%d",
                    phase, i, ok and "yes" or "no", fmt_opt(st),
                    fmt_opt(cs and cs.err_data), fmt_opt(cs and cs.notify_bits),
                    fmt_opt(cs and cs.frame_id), fmt_opt(cs and cs.sof_ts),
                    fmt_opt(cs and cs.eof_ts), wall))
    ph.n = ph.n + 1
    ph.wall_sum = ph.wall_sum + wall
    local key = st and tostring(st) or (ok and "ok" or "fail")
    ph.hist[key] = (ph.hist[key] or 0) + 1
    if ok then
        ph.success = ph.success + 1
        if cs then
            -- frame_id is the sensor's 8-bit frame counter: it wraps at
            -- 256, so a step of 1..127 modulo 256 counts as forward.
            if ph.last_fid ~= nil then
                local step = (cs.frame_id - ph.last_fid) & 0xff
                if step < 1 or step > 127 then ph.monotonic = false end
            end
            ph.last_fid = cs.frame_id
            local d = cs.sof_eof_ns
            if d >= 0 then
                if ph.int_ref == nil then ph.int_ref = d end
                local dev = d - ph.int_ref
                ph.int_n = ph.int_n + 1
                ph.int_dsum = ph.int_dsum + dev
                ph.int_dsumsq = ph.int_dsumsq + 1.0 * dev * dev
            end
            if ph.last_sof ~= nil then
                local g = (cs.sof_us31 - ph.last_sof) & 0x7fffffff
                ph.gap_n = ph.gap_n + 1
                ph.gap_sum = ph.gap_sum + g
            end
            ph.last_sof = cs.sof_us31
        end
    end
end

local function new_phase(name)
    return { name = name, n = 0, success = 0, hist = {}, monotonic = true,
             wall_sum = 0, int_n = 0, int_ref = nil, int_dsum = 0, int_dsumsq = 0.0,
             gap_n = 0, gap_sum = 0 }
end

local function summarize(ph)
    local keys = {}
    for k in pairs(ph.hist) do keys[#keys + 1] = k end
    table.sort(keys)
    local parts = {}
    for _, k in ipairs(keys) do parts[#parts + 1] = k .. ":" .. ph.hist[k] end
    local mean_ns = ph.int_n > 0 and (ph.int_ref + ph.int_dsum / ph.int_n) or 0
    local sd_ns = stddev(ph.int_dsum, ph.int_dsumsq, ph.int_n)
    local gap_us = ph.gap_n > 0 and (ph.gap_sum / ph.gap_n) or 0
    local wall_us = ph.n > 0 and (ph.wall_sum / ph.n) or 0
    ph.sof_eof_mean_ns = mean_ns
    ph.sof_eof_std_ns = sd_ns
    P(string.format("metrics summary phase=%s n=%d success=%d status_hist=%s "
                    .. "frame_id_monotonic=%s sof_eof_mean_ns=%.0f "
                    .. "sof_eof_std_ns=%.0f sof_eof_mean_us=%.1f "
                    .. "sof_eof_std_us=%.1f sof_gap_mean_us=%.1f "
                    .. "capture_wall_mean_us=%.0f",
                    ph.name, ph.n, ph.success, table.concat(parts, ","),
                    (ph.int_n > 0) and (ph.monotonic and "yes" or "no") or "na",
                    mean_ns, sd_ns, mean_ns / 1000, sd_ns / 1000, gap_us,
                    wall_us))
    result.phases[ph.name] = ph
end

P(string.format("metrics begin camera=%s n=%d reopen=%s zeros=%s reopen_n=%d bayer_frames=%d",
                cam_name, N, do_reopen and "yes" or "no", do_zeros and "yes" or "no",
                REOPEN_N, BAYER_FRAMES))

local t_open = slm.uptime_us()
local cam = slm.camera.open(cam_name)
count(cam ~= nil)
P(string.format("metrics open phase=b2b ok=%s wall_us=%d",
                cam and "yes" or "no", slm.uptime_us() - t_open))
if cam == nil then
    P(string.format("metrics end ok=no reason=open_failed captures=%d success=%d",
                    caps.n, caps.ok))
    return
end

local b2b = new_phase("b2b")
for i = 1, N do capture_once(cam, "b2b", i, b2b) end
summarize(b2b)

-- Close/re-open (opt-in): the RCE channel and the sensor are brought
-- up again, leaking the old channel.
if do_reopen then
    cam:close()
    if is_imx then slm.camera.imx219_session_reset() end
    t_open = slm.uptime_us()
    cam = slm.camera.open(cam_name)
    count(cam ~= nil)
    P(string.format("metrics open phase=reopen ok=%s wall_us=%d",
                    cam and "yes" or "no", slm.uptime_us() - t_open))
    if cam == nil then
        P(string.format("metrics end ok=no reason=reopen_failed captures=%d success=%d",
                        caps.n, caps.ok))
        return
    end
    local reopen = new_phase("reopen")
    for i = 1, REOPEN_N do capture_once(cam, "reopen", i, reopen) end
    summarize(reopen)
end

-- ------------------------------------------------------------------
-- 2. Per-Bayer-channel statistics, averaged over BAYER_FRAMES frames
-- ------------------------------------------------------------------
local acc = {}
for _, c in ipairs(CH) do
    acc[c] = { mean = 0, var = 0, min = math.huge, max = -math.huge, hist = {},
               fm_ref = nil, fm_dsum = 0.0, fm_dsumsq = 0.0 }
    for b = 1, 16 do acc[c].hist[b] = 0 end
end
local frames = 0
for k = 1, BAYER_FRAMES do
    local fid = cam:capture()
    count(fid ~= nil)
    local st, rc = nil, nil
    if fid ~= nil then st, rc = slm.camera.bayer_stats(cam_name) end
    if st == nil then
        P(string.format("metrics bayer_frame k=%d ok=no rc=%s", k, fmt_opt(rc)))
    else
        frames = frames + 1
        if do_zeros then
            for _, c in ipairs(CH) do
                local s = st[c]
                P(string.format("metrics bayer_zeros k=%d ch=%s zeros=%d zero_rows=%d "
                                .. "row_range=%d..%d col_range=%d..%d",
                                k, c, s.zeros, s.zero_rows, s.zero_row_min,
                                s.zero_row_max, s.zero_col_min, s.zero_col_max))
            end
        end
        for _, c in ipairs(CH) do
            local s = st[c]
            local fm = s.mean_milli / 1000
            if acc[c].fm_ref == nil then acc[c].fm_ref = fm end
            local dev = fm - acc[c].fm_ref
            acc[c].fm_dsum = acc[c].fm_dsum + dev
            acc[c].fm_dsumsq = acc[c].fm_dsumsq + dev * dev
            acc[c].mean = acc[c].mean + fm
            acc[c].var = acc[c].var + s.var_milli / 1000
            acc[c].mean_milli = s.mean_milli
            acc[c].var_milli = s.var_milli
            acc[c].zeros = s.zeros
            acc[c].zero_rows = s.zero_rows
            if s.min < acc[c].min then acc[c].min = s.min end
            if s.max > acc[c].max then acc[c].max = s.max end
            for b = 1, 16 do acc[c].hist[b] = acc[c].hist[b] + s.hist[b] end
        end
    end
end
for _, c in ipairs(CH) do
    local a = acc[c]
    if frames > 0 then
        local h = {}
        for b = 1, 16 do h[b] = string.format("%.0f", a.hist[b] / frames) end
        a.mean = a.mean / frames
        a.var = a.var / frames
        a.frame_mean_std = stddev(a.fm_dsum, a.fm_dsumsq, frames)
        P(string.format("metrics bayer ch=%s frames=%d mean=%.2f var=%.1f "
                        .. "std=%.2f frame_mean_std=%.3f min=%d max=%d hist=%s",
                        c, frames, a.mean, a.var, math.sqrt(a.var), a.frame_mean_std,
                        math.tointeger(a.min) or 0, math.tointeger(a.max) or 0,
                        table.concat(h, ",")))
    else
        P(string.format("metrics bayer ch=%s frames=0", c))
    end
    result.bayer[c] = a
end
result.bayer_frames = frames

-- ------------------------------------------------------------------
-- 3. Gain/exposure response (camera_sweep.lua grid)
-- ------------------------------------------------------------------
local grid = {
    { 192, 0x0100, 0x0640 },
    { 192, 0x0200, 0x0640 },
    { 192, 0x0400, 0x0640 },
    { 232, 0x0100, 0x0640 },
    { 232, 0x0200, 0x0640 },
    { 232, 0x0400, 0x0640 },
    -- Exposure series at fixed gain (A=232 D=0x0200).
    { 232, 0x0200, 400 },
    { 232, 0x0200, 800 },
    { 232, 0x0200, 1600 },
}

-- Sample value at which the cumulative green histogram crosses `frac`
-- (bin lower edge; 64-sample resolution).
local function green_pct(st, frac)
    local total = st.Gr.count + st.Gb.count
    local run = 0
    for b = 1, 16 do
        run = run + st.Gr.hist[b] + st.Gb.hist[b]
        if run >= frac * total then return (b - 1) * 64 end
    end
    return 960
end

if is_imx then
    local a0, d0 = slm.camera.imx219_get_gain()
    local e0 = slm.camera.imx219_get_exposure()
    for i, t in ipairs(grid) do
        local grc = slm.camera.imx219_set_gain(t[1], t[2])
        local erc = slm.camera.imx219_set_exposure(t[3])
        -- First frame after the live write, then the measured one.
        local fid1 = cam:capture()
        count(fid1 ~= nil)
        local st1 = fid1 and slm.camera.bayer_stats(cam_name) or nil
        local first = st1 and (st1.Gr.mean_milli + st1.Gb.mean_milli) / 2000 or nil
        local fid = cam:capture()
        count(fid ~= nil)
        local st = fid and slm.camera.bayer_stats(cam_name) or nil
        if st == nil then
            P(string.format("metrics sweep i=%d A=%d D=0x%04x E=%d ok=no "
                            .. "set_gain_rc=%d set_exp_rc=%d",
                            i, t[1], t[2], t[3], grc, erc))
        else
            local gmean = (st.Gr.mean_milli + st.Gb.mean_milli) / 2000
            local gmin = math.min(st.Gr.min, st.Gb.min)
            local gmax = math.max(st.Gr.max, st.Gb.max)
            local p01, p99 = green_pct(st, 0.01), green_pct(st, 0.99)
            P(string.format("metrics sweep i=%d A=%d D=0x%04x E=%d ok=yes "
                            .. "green_mean=%.2f first_green_mean=%s green_min=%d green_max=%d "
                            .. "green_p01=%d green_p99=%d set_gain_rc=%d set_exp_rc=%d",
                            i, t[1], t[2], t[3], gmean,
                            first and string.format("%.2f", first) or "na",
                            gmin, gmax, p01, p99, grc, erc))
            result.sweep[i] = gmean
        end
    end
    slm.camera.imx219_set_gain(a0, d0)
    slm.camera.imx219_set_exposure(e0)
    P(string.format("metrics sweep_restore A=%d D=0x%04x E=%d", a0, d0, e0))
else
    P("metrics sweep skipped=yes reason=not_imx219")
end

-- ------------------------------------------------------------------
-- 4. MNIST on the current scene
-- ------------------------------------------------------------------
local fid, w, h, bayer = cam:capture()
count(fid ~= nil)
local bytes, prc = nil, nil
if fid ~= nil then
    -- preprocess_mnist captures a frame of its own (rc -2 = that failed).
    bytes, prc = slm.camera.preprocess_mnist(fid, w, h, bayer, cam_name)
    count(bytes ~= nil or prc ~= -2)
end
-- Reuse a loaded MNIST model (the boot preload, usually) instead of
-- taking a new registry slot on every run.
local mid = nil
if bytes then
    mid = slm.model_find("mnist")
    if mid == nil or mid < 0 then
        mid = slm.model_load_mnist()
        result.model_loaded = true
    end
end
if bytes == nil or mid == nil or mid < 0 then
    P(string.format("metrics mnist ok=no capture=%s preprocess_rc=%s mid=%s",
                    fid and "yes" or "no", fmt_opt(prc), fmt_opt(mid)))
else
    local logits, argmax = slm.model_infer_bytes(mid, bytes)
    if logits == nil then
        P("metrics mnist ok=no reason=infer_failed")
    else
        local l = {}
        for j = 0, 9 do
            l[#l + 1] = string.format("%.4f", string.unpack("<f", logits, 1 + j * 4))
        end
        P(string.format("metrics mnist ok=yes argmax=%d logits=%s",
                        argmax, table.concat(l, ",")))
        result.mnist = argmax
        result.model_id = mid
    end
end

cam:close()
result.total_ok, result.total_n = caps.ok, caps.n
P(string.format("metrics end ok=%s captures=%d success=%d",
                (caps.ok == caps.n) and "yes" or "no", caps.n, caps.ok))
