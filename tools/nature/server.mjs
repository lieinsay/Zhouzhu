// 本机操作台与同协议命令行入口，不启动浏览器。
import {createServer} from "node:http";
import {readFileSync,createReadStream,statSync} from "node:fs";
import {Groups} from "./groups.mjs";
import {listCases} from "./cases.mjs";
import path from "node:path";
import {parseArgs} from "node:util";
import {setTimeout as delay} from "node:timers/promises";
import {here, repo, Workspace} from "./workspace.mjs";

const {values} = parseArgs({options:{
  port:{type:"string", default:"4195"}, root:{type:"string", default:path.join(repo, "build/nature")},
  samples:{type:"string"},
  p1:{type:"string",default:path.join(repo,"build/p1-20261223/d-all")},
  stop:{type:"boolean"}, seed:{type:"string"}, input:{type:"string"}, full:{type:"boolean"}, help:{type:"boolean"}
}});
const port = Number(values.port);
const host = "127.0.0.1:" + port;
const url = "http://" + host;
const files = new Map(["index.html","icon.svg","style.css","app.mjs","planet.mjs","layers.mjs","globe.mjs","surface.mjs","probe.mjs","recipe.mjs","editor.mjs","versions.mjs","workbench.css","islands.mjs","islands.css","terrain.mjs","flight.mjs"].map(name =>
  [name === "index.html" ? "/" : "/" + name, name]));

function serve() {
  const workspace = new Workspace(path.resolve(values.root));
  const groups = new Groups(workspace,values.p1,{idleMs:30000});
  if(values.samples)groups.samples=path.resolve(values.samples);
  const server = createServer({requestTimeout:10000, headersTimeout:8000}, async (req, res) => {
    function send(payload, status = 200, type = "application/json; charset=utf-8") {
      res.writeHead(status, {
        "Content-Type":type, "Cache-Control":"no-store", "X-Content-Type-Options":"nosniff",
        "Content-Security-Policy":"default-src 'self'; style-src 'self' 'unsafe-inline'; object-src 'none'; base-uri 'none'; frame-ancestors 'none'"
      });
      res.end(Buffer.isBuffer(payload) ? payload : JSON.stringify(payload));
    }
    try {
      if (req.headers.host !== host || (req.headers.origin && req.headers.origin !== url))
        return send({error:"仅允许本机同源访问"}, 403);
      const route = req.url.split("?")[0];
      const group=/^\/api\/groups\/(p1|[0-9a-f]{32})\/(\d{1,5})(\/view)?$/.exec(route);
      const atlas=/^\/api\/atlas\/([0-9a-f]{32})(?:\/(\d{1,5}))?$/.exec(route);
      const audit=/^\/api\/review\/([0-9a-f]{32})\/(\d{1,5})$/.exec(route);
      if (req.method === "GET") {
        if(audit)return send(groups.details(groups.information(audit[1],Number(audit[2]))));
        if(route==="/api/cases")return send(listCases(workspace));
        if(atlas)return send(atlas[2] ? groups.displayCoast(groups.information(atlas[1],Number(atlas[2]))) : groups.catalog(atlas[1]));
        if(route==="/api/samples")return send(groups.pinned());
        if (files.has(route)) {
          const file = files.get(route);
          const mime = {html:"text/html",css:"text/css",mjs:"text/javascript",svg:"image/svg+xml"}[file.split(".")[1]];
          return send(readFileSync(path.join(here, file)), 200, mime + "; charset=utf-8");
        }
        if(group&&!group[3]) return send(groups.status(groups.information(group[1],Number(group[2]))));
        if (route === "/api/jobs") return send({service:"zhouzhu.nature.v2",atlas:true,review:true,jobs:workspace.list(),activity:groups.activity()});
        const match = /^\/api\/jobs\/([0-9a-f]{32})(\/(planet\.bin|export))?$/.exec(route);
        if (match && workspace.jobs.has(match[1])) {
          if (!match[2]) return send(workspace.jobs.get(match[1]));
          if(match[3]==="export") {
            const bundle=workspace.export(match[1]);
            res.setHeader("Content-Disposition","attachment; filename=planet-"+match[1]+".zzn");
            return send(bundle,200,"application/octet-stream");
          }
          return send(workspace.load(match[1]), 200, "application/octet-stream");
        }
      }
      if (req.method === "POST") {
        const size = Number(req.headers["content-length"]);
        const importing=route==="/api/import";
        if (!(size>0 && size<=(importing?16*1024*1024:16384)) || req.headers["transfer-encoding"] ||
            req.headers["content-type"]!==(importing?"application/octet-stream":"application/json"))
          return send({error:"请求格式或大小不符"}, 400);
        const parts = [];
        for await (const chunk of req) parts.push(chunk);
        if(importing) return send(workspace.import(Buffer.concat(parts)),201);
        const body = JSON.parse(Buffer.concat(parts));
        if(atlas&&!atlas[2])return send(groups.manage(atlas[1],body));
        if(group) {
          const info=groups.information(group[1],Number(group[2]));
          if(!group[3]) return send(groups.launch(info,body.rebuild===true,body.priority),202);
          const file=await groups.view(info,body);
          if(res.destroyed) return;
          res.writeHead(200,{"Content-Type":["point","interior"].includes(body.mode)?"application/json":"application/octet-stream",
            "Content-Length":statSync(file).size,"Cache-Control":"no-store","X-Content-Type-Options":"nosniff"});
          const input=createReadStream(file);
          res.on("close",()=>input.destroy());
          input.on("error",()=>res.destroy()).pipe(res);
          return;
        }
        if (route === "/api/jobs") {
          if (workspace.active) return send({error:"已有生成任务"}, 409);
          return send(workspace.start(body), 202);
        }
        const action=/^\/api\/jobs\/([a-f0-9]{32})\/(pin|delete)$/.exec(route);
        if(action && action[2]==="pin") return send(workspace.pin(action[1],body.pinned));
        if(action && action[2]==="delete" && body.confirm===action[1]) {
          if(groups.active(action[1])||groups.activity().some(t=>t.id===action[1])) throw Error("岛群正在构建，当前版本受保护");
          workspace.remove(action[1]);
          return send({deleted:action[1]});
        }
        if (route === "/api/stop" && body.service === "zhouzhu.nature.v2") {
          send({stopping:true});
          return stop();
        }
      }
      send({error:"找不到资源"}, 404);
    } catch (error) {
      send({error:error.message}, 400);
    }
  });
  function stop() {
    groups.close();
    workspace.active?.abort();
    server.close();
  }
  process.once("SIGINT", stop);
  process.once("SIGTERM", stop);
  server.listen(port, "127.0.0.1", () => console.log("自然世界生成器", url + "/", workspace.root));
}

async function client() {
  async function api(route, body) {
    const response = await fetch(url + route, body && {
      method:"POST", headers:{"Content-Type":"application/json"}, body:JSON.stringify(body)
    });
    const data = await response.json();
    if (!response.ok) throw new Error(data.error);
    return data;
  }
  const {service} = await api("/api/jobs");
  if (service !== "zhouzhu.nature.v2") throw new Error("该端口并非新版自然世界生成器");
  if (values.stop) return api("/api/stop", {service});
  if(values.input!==undefined && values.seed!==undefined) throw Error("请选择种子或参数文件之一");
  if(values.input===undefined && !/^\d{1,10}$/.test(values.seed)) throw new Error("请输入整数种子");
  const request=values.input!==undefined ? JSON.parse(readFileSync(values.input,"utf8")) : {seed:Number(values.seed)};
  if(values.full) request.full=true;
  let job = await api("/api/jobs",request);
  while (job.status === "running") {
    await delay(150);
    job = await api("/api/jobs/" + job.id);
  }
  console.log(JSON.stringify(job, null, 2));
  if (job.status !== "ready") process.exitCode = 1;
}

if (values.help) {
  console.log("node tools/nature/server.mjs [--port 4195] [--root build/nature] [--seed 42 | --input recipe.json | --stop] [--full]");
} else if (!Number.isInteger(port) || port < 1 || port > 65535) {
  throw new Error("端口无效");
} else if (values.stop || values.seed !== undefined || values.input !== undefined) {
  await client();
} else {
  serve();
}
