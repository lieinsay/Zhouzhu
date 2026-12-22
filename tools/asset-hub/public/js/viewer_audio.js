// Interactive Web Audio Waveform Player + Live dB Gain + Loop + Random Variant Audition

let sharedAudioCtx = null;

function getAudioContext() {
  if (!sharedAudioCtx) {
    const Ctx = window.AudioContext || window.webkitAudioContext;
    sharedAudioCtx = new Ctx();
  }
  if (sharedAudioCtx.state === "suspended") {
    sharedAudioCtx.resume().catch(() => {});
  }
  return sharedAudioCtx;
}

function dbToLinear(db) {
  return Math.pow(10, Number(db || 0) / 20);
}

// One-shot quick play for grid cards (prevents overlapping voices)
let quickAudioEl = null;
let quickPlayBtn = null;

export function toggleQuickAudio(url, btnEl) {
  if (quickAudioEl && quickPlayBtn === btnEl && !quickAudioEl.paused) {
    quickAudioEl.pause();
    btnEl.classList.remove("playing");
    btnEl.textContent = "▶";
    return;
  }
  stopQuickAudio();
  const audio = new Audio(url);
  quickAudioEl = audio;
  quickPlayBtn = btnEl;
  btnEl.classList.add("playing");
  btnEl.textContent = "■";
  audio.addEventListener("ended", () => {
    if (quickPlayBtn === btnEl) {
      btnEl.classList.remove("playing");
      btnEl.textContent = "▶";
    }
  });
  audio.play().catch(() => {
    btnEl.classList.remove("playing");
    btnEl.textContent = "▶";
  });
}

export function stopQuickAudio() {
  if (quickAudioEl) {
    quickAudioEl.pause();
    quickAudioEl = null;
  }
  if (quickPlayBtn) {
    quickPlayBtn.classList.remove("playing");
    quickPlayBtn.textContent = "▶";
    quickPlayBtn = null;
  }
}

export async function auditionRandomVariant(urls, { volumeDb = 0, pitchJitter = 0.06 } = {}) {
  if (!urls || !urls.length) return;
  stopQuickAudio();
  const ctx = getAudioContext();
  const picked = urls[Math.floor(Math.random() * urls.length)];
  const res = await fetch(picked);
  const buf = await ctx.decodeAudioData(await res.arrayBuffer());
  const src = ctx.createBufferSource();
  const gain = ctx.createGain();
  src.buffer = buf;
  const jitter = (Math.random() * 2 - 1) * Number(pitchJitter || 0);
  src.playbackRate.value = Math.max(0.5, Math.min(2.0, 1 + jitter));
  gain.gain.value = dbToLinear(volumeDb);
  src.connect(gain);
  gain.connect(ctx.destination);
  src.start();
}

export function mountAudioViewer(container, url, options = {}) {
  let disposed = false;
  let audioBuffer = null;
  let sourceNode = null;
  let gainNode = null;
  let isPlaying = false;
  let startTimeCtx = 0;
  let offsetSec = 0;
  let rafId = 0;
  let loop = Boolean(options.loop);
  let volumeDb = Number(options.volumeDb ?? 0);

  container.innerHTML = `
    <div class="audio-widget">
      <canvas class="waveform-canvas"></canvas>
      <div class="audio-controls-row">
        <div class="action-row">
          <button type="button" class="btn btn-accent btn-sm js-play">▶ 播放</button>
          <button type="button" class="btn btn-sm js-loop">${loop ? "🔁 循环开" : "🔁 循环关"}</button>
        </div>
        <span class="audio-time js-time">加载波形…</span>
      </div>
    </div>
  `;

  const canvas = container.querySelector(".waveform-canvas");
  const playBtn = container.querySelector(".js-play");
  const loopBtn = container.querySelector(".js-loop");
  const timeEl = container.querySelector(".js-time");

  let peaks = [];

  function computePeaks(buf, bins = 96) {
    const ch = buf.getChannelData(0);
    const step = Math.max(1, Math.floor(ch.length / bins));
    const arr = [];
    for (let i = 0; i < bins; i++) {
      let max = 0;
      const start = i * step;
      const end = Math.min(ch.length, start + step);
      for (let j = start; j < end; j++) {
        const v = Math.abs(ch[j]);
        if (v > max) max = v;
      }
      arr.push(max);
    }
    return arr;
  }

  function currentPos() {
    if (!audioBuffer) return 0;
    if (!isPlaying) return offsetSec;
    const ctx = getAudioContext();
    const elapsed = ctx.currentTime - startTimeCtx + offsetSec;
    return loop ? elapsed % audioBuffer.duration : Math.min(audioBuffer.duration, elapsed);
  }

  function drawWave() {
    if (disposed) return;
    const dpr = Math.min(window.devicePixelRatio || 1, 2);
    const w = Math.max(1, Math.floor(canvas.clientWidth * dpr));
    const h = Math.max(1, Math.floor(canvas.clientHeight * dpr));
    if (canvas.width !== w || canvas.height !== h) {
      canvas.width = w;
      canvas.height = h;
    }
    const ctx2d = canvas.getContext("2d");
    ctx2d.clearRect(0, 0, w, h);

    if (!peaks.length) return;
    const dur = audioBuffer ? audioBuffer.duration : 1;
    const cur = currentPos();
    const progress = dur > 0 ? cur / dur : 0;

    const barW = w / peaks.length;
    const mid = h / 2;
    for (let i = 0; i < peaks.length; i++) {
      const frac = i / peaks.length;
      const amp = Math.max(0.05, peaks[i]) * (h * 0.44);
      ctx2d.fillStyle = frac <= progress ? "#0f766e" : "#94a3b8";
      ctx2d.fillRect(i * barW + 1, mid - amp, Math.max(1, barW - 2), amp * 2);
    }
    // Playhead line
    ctx2d.fillStyle = "#dc2626";
    ctx2d.fillRect(progress * w - 1, 0, 2, h);

    timeEl.textContent = `${cur.toFixed(2)}s / ${dur.toFixed(2)}s`;
    if (isPlaying) {
      rafId = requestAnimationFrame(drawWave);
    }
  }

  function stopPlayback(resetOffset = false) {
    if (sourceNode) {
      try { sourceNode.onended = null; sourceNode.stop(); } catch {}
      sourceNode.disconnect();
      sourceNode = null;
    }
    if (gainNode) {
      gainNode.disconnect();
      gainNode = null;
    }
    if (isPlaying && !resetOffset) {
      offsetSec = currentPos();
    }
    if (resetOffset) offsetSec = 0;
    isPlaying = false;
    if (rafId) { cancelAnimationFrame(rafId); rafId = 0; }
    playBtn.textContent = "▶ 播放";
    drawWave();
  }

  function startPlayback(fromSec = offsetSec) {
    if (!audioBuffer || disposed) return;
    stopQuickAudio();
    stopPlayback(false);
    const ctx = getAudioContext();
    const src = ctx.createBufferSource();
    const gain = ctx.createGain();
    src.buffer = audioBuffer;
    src.loop = loop;
    gain.gain.value = dbToLinear(volumeDb);
    src.connect(gain);
    gain.connect(ctx.destination);
    offsetSec = Math.max(0, Math.min(fromSec, Math.max(0, audioBuffer.duration - 0.01)));
    startTimeCtx = ctx.currentTime;
    sourceNode = src;
    gainNode = gain;
    isPlaying = true;
    playBtn.textContent = "⏸ 暂停";
    src.onended = () => {
      if (!loop && sourceNode === src) {
        stopPlayback(true);
      }
    };
    src.start(0, offsetSec);
    drawWave();
  }

  playBtn.addEventListener("click", () => {
    if (isPlaying) stopPlayback(false);
    else startPlayback(offsetSec);
  });

  loopBtn.addEventListener("click", () => {
    loop = !loop;
    loopBtn.textContent = loop ? "🔁 循环开" : "🔁 循环关";
    if (sourceNode) sourceNode.loop = loop;
    if (options.onLoopToggle) options.onLoopToggle(loop);
  });

  canvas.addEventListener("click", (e) => {
    if (!audioBuffer) return;
    const rect = canvas.getBoundingClientRect();
    const ratio = Math.max(0, Math.min(1, (e.clientX - rect.left) / rect.width));
    offsetSec = ratio * audioBuffer.duration;
    if (isPlaying) startPlayback(offsetSec);
    else drawWave();
  });

  // Load and decode audio
  (async () => {
    try {
      const res = await fetch(url);
      if (!res.ok) throw new Error("音频加载失败");
      const raw = await res.arrayBuffer();
      const ctx = getAudioContext();
      audioBuffer = await ctx.decodeAudioData(raw);
      if (disposed) return;
      peaks = computePeaks(audioBuffer, 96);
      drawWave();
      if (options.onDecoded) {
        options.onDecoded({
          durationSec: Number(audioBuffer.duration.toFixed(3)),
          channels: audioBuffer.numberOfChannels,
          sampleRate: audioBuffer.sampleRate,
        });
      }
    } catch {
      if (!disposed) timeEl.textContent = "音频解码失败";
    }
  })();

  return {
    setVolumeDb(db) {
      volumeDb = Number(db || 0);
      if (gainNode) gainNode.gain.value = dbToLinear(volumeDb);
    },
    setLoop(val) {
      loop = Boolean(val);
      loopBtn.textContent = loop ? "🔁 循环开" : "🔁 循环关";
      if (sourceNode) sourceNode.loop = loop;
    },
    destroy() {
      disposed = true;
      stopPlayback(true);
    },
  };
}
