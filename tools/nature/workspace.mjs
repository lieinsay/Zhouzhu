import fs from "node:fs";
import path from "node:path";
import {randomUUID, createHash} from "node:crypto";
import {spawn} from "node:child_process";
import {createInterface} from "node:readline";
import {readPlanet} from "./planet.mjs";

export const here = import.meta.dirname;
export const repo = path.resolve(here, "../..");
const program = path.join(repo, "cmake-build-debug", process.platform === "win32" ? "zhouzhu_gen.exe" : "zhouzhu_gen");
const stages = ["准备独立目录", "行星与历法", "背景风与风带", "浮石板块与岛群", "环流与四季降水", "导出行星", "读回校验", "已保存"];
const hash = bytes => createHash("sha256").update(bytes).digest("hex");

function runPlanet(exe, folder, seed, progress, signal) {
  // 使用相对参数，避免 Windows 窄字符 argv 损坏含中文的输出路径。
  const child = spawn(exe, ["planet", "--atlas", "1", "--config", "config.tsv", "--seed", String(seed), "--out", "."],
    {cwd:folder, windowsHide:true, stdio:["ignore","pipe","pipe"], timeout:180000, signal});
  return new Promise((resolve, reject) => {
    let error = "";
    child.stderr.setEncoding("utf8").on("data", data => { error = (error + data).slice(-2048); });
    const lines = createInterface({input:child.stdout});
    lines.on("line", line => {
      const match = /^atlas ([1-5]) ([\d.]+)$/.exec(line);
      if (match) progress(Number(match[1]), Number(match[2]));
    });
    child.once("error", reject);
    child.once("close", (code, reason) => {
      if (code === 0) resolve();
      else reject(new Error(error.trim() || "生成器退出 " + (reason || code)));
    });
  });
}

export class Workspace {
  constructor(root, exe = program) {
    this.root = root;
    this.exe = exe;
    this.jobs = new Map();
    fs.mkdirSync(root, {recursive:true});
    for (const dir of fs.readdirSync(root, {withFileTypes:true})) {
      if (!dir.isDirectory() || !/^[0-9a-f]{32}$/.test(dir.name)) continue;
      try {
        const record = JSON.parse(fs.readFileSync(path.join(root, dir.name, "job.json"), "utf8"));
        if (record.id !== dir.name || record.schema !== 1) throw new Error("无效任务清单");
        if (record.status === "running") {
          // 旧进程未完成提交，半包不参与版本列表。
          record.status = "failed";
          record.error = "上次服务中断，未发布。可用原种子重试。";
        }
        this.jobs.set(record.id, record);
      } catch (e) {
        console.error(dir.name, e.message);
      }
    }
  }

  list() {
    return Array.from(this.jobs.values()).sort((a, b) => b.started - a.started);
  }

  save(job) {
    const folder = path.join(this.root, job.id);
    const temp = path.join(folder, "job.tmp");
    fs.writeFileSync(temp, JSON.stringify(job, null, 2) + "\n");
    fs.renameSync(temp, path.join(folder, "job.json"));
  }

  load(id) {
    const job = this.jobs.get(id);
    if (job?.status !== "ready") throw new Error("该版本未发布");
    const folder = path.join(this.root, id);
    const bytes = fs.readFileSync(path.join(folder, "planet.bin"));
    if (hash(bytes) !== job.sha256 || hash(fs.readFileSync(path.join(folder, "config.tsv"))) !== job.configHash)
      throw new Error("产物或配置校验失败，保留当前视图。请用原种子另建版本。");
    return bytes;
  }

  start(seed) {
    if (!Number.isInteger(seed) || seed < 0 || seed > 0xffffffff) throw new Error("种子须为 0 至 4294967295 的整数");
    if (this.active) throw new Error("已有生成任务，请等它结束");
    const id = randomUUID().replaceAll("-", "");
    const job = {schema:1, id, seed, status:"running", started:Date.now(), log:[], rules:"planet ①–④ / atlas 1"};
    fs.mkdirSync(path.join(this.root, id));
    this.jobs.set(id, job);
    this.active = new AbortController();
    this.generate(job, this.active.signal);
    return job;
  }

  async generate(job, signal) {
    const folder = path.join(this.root, job.id);
    const start = performance.now();
    const elapsed = () => Math.round(performance.now() - start);
    const progress = (step, nativeSeconds) => {
      job.step = step;
      job.stage = stages[step];
      job.log.push({step, stage:job.stage, ms:elapsed(), nativeSeconds});
    };
    try {
      progress(0);
      const config = fs.readFileSync(path.join(here, "defaults.tsv"));
      fs.writeFileSync(path.join(folder, "config.tsv"), config);
      job.configHash = hash(config);
      if (!fs.existsSync(this.exe)) throw new Error("找不到生成器，请先构建 zhouzhu_gen_cli 再重试");
      job.binaryHash = hash(fs.readFileSync(this.exe));
      this.save(job);
      await runPlanet(this.exe, folder, job.seed, progress, signal);
      if (signal.aborted) throw new Error("任务已取消");
      progress(6);
      const bytes = fs.readFileSync(path.join(folder, "planet.bin"));
      const {count, cols, grids, plates, head, axis} = readPlanet(bytes, job.seed);
      job.sha256 = hash(bytes);
      job.bytes = bytes.length;
      job.checks = {count, cols, grids, plates, cells:axis.width * axis.rows, source:head.source};
      progress(7);
      job.ms = elapsed();
      job.status = "ready";
      this.save(job);
    } catch (error) {
      job.status = "failed";
      job.error = signal.aborted ? "任务已取消" : error.message;
      job.ms = elapsed();
      try { this.save(job); } catch (e) { job.error += " · 无法保存任务记录 " + e.message; }
      console.error(job.id, job.error);
    } finally {
      this.active = null;
    }
  }
}
