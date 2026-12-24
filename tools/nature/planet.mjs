// ZZPL v1 的操作台子集。服务发布前和浏览器切换版本前执行相同的完整检查。
const TYPES = [Float32Array, Int32Array, Int16Array, Uint8Array];
const TEXT = new TextDecoder("utf-8", {fatal: true});

function requireValue(ok, reason) {
  if (!ok) throw new Error("planet.bin · " + reason);
}

export function readPlanet(bytes, expectedSeed) {
  const view = new DataView(bytes.buffer, bytes.byteOffset, bytes.byteLength);
  let offset = 0;
  function take(size) {
    const start = offset;
    offset += size;
    requireValue(offset <= bytes.length, "文件截断，偏移 " + start);
    return start;
  }
  const u8 = () => view.getUint8(take(1));
  const u16 = () => view.getUint16(take(2), true);
  const u32 = () => view.getUint32(take(4), true);
  const f32 = () => view.getFloat32(take(4), true);
  const text = size => TEXT.decode(bytes.subarray(take(size), offset));
  requireValue(text(4) === "ZZPL" && u32() === 1, "格式不符");
  const seed = u32(), count = u32(), cols = u32(), grids = u32();
  requireValue(seed === expectedSeed && count > 0, "种子或岛群数不符");
  const head = Object.create(null);
  for (const line of text(u32()).trim().split("\n")) {
    const [key, ...values] = line.split(" ");
    head[key] = key === "source" ? values.join(" ") : values.map(Number);
  }
  for (const [key, length] of Object.entries({
    radius_km:1, rotation_hr:1, tilt_deg:1, insolation_rel:1, bands:4, calendar:5, g_storm:3,
    vertical:7, season_shift:4, precip_mm_ref:1, moisture_res_deg:1, atlas:1
  })) {
    requireValue(head[key]?.length === length && head[key].every(Number.isFinite), "缺少或无效头字段 " + key);
  }
  const natural=head.atlas[0]===2;
  requireValue((natural || head.atlas[0]===1) && head.source?.startsWith("seed" + seed + " ") &&
    head.calendar[1] === 4 && head.precip_mm_ref[0] > 0 && head.radius_km[0] > 0, "操作台版本或来源不符");
  requireValue(grids===35 && cols===(natural?32:27) && count<=20000, "列数与规则不符");

  const groups = Object.create(null), fields = Object.create(null), names = Object.create(null);
  let axis;
  function readColumn(isGrid) {
    const name = text(u8()), key = name.split(".").at(-1);
    requireValue(/^s0[34]\.[a-z0-9_.]+$/.test(name),"列名不合法");
    const target = isGrid ? fields : groups;
    requireValue(!Object.hasOwn(target, key), "重复字段 " + name);
    let n = count;
    if (isGrid) {
      const rows = u16(), width = u16(), lat0 = f32(), lon0 = f32(), dy = f32(), dx = f32();
      const edge = name.startsWith("s04.band_local.");
      requireValue(width===360 && dx===1 && lon0 === -180 + dx / 2 &&
        (edge ? rows === 8 && lat0 === 0 && dy === 1 : rows * dy === 180 && lat0 === -90 + dy / 2),
        "网格范围异常 " + name);
      if (!axis && !edge) axis = {rows, width, lat0, lon0, dx, dy};
      requireValue(axis?.width === width && (edge || axis.rows === rows), "网格不一致 " + name);
      n = rows * width;
    }
    const Type = TYPES[u8()];
    requireValue(Type, "列类型异常 " + name);
    // 变长列名使许多数组未按 4 字节对齐。
    const start = take(n * Type.BYTES_PER_ELEMENT);
    const data = new Type(bytes.buffer.slice(bytes.byteOffset + start, bytes.byteOffset + offset));
    if (Type === Float32Array) {
      for (let i = 0; i < n; i++) requireValue(Number.isFinite(data[i]), name + " 存在非有限值");
    }
    target[key] = data;
    names[(isGrid ? "grid." : "group.") + key] = name;
  }
  for (let col = 0; col < cols; col++) readColumn(false);
  for (let grid = 0; grid < grids; grid++) readColumn(true);
  requireValue(offset === bytes.length, "多余字节");
  const shared = "precip temp storm stability season_range share0 share1 share2 share3";
  function validate(data, keys, size) {
    for (const k of (shared + " " + keys).split(" ")) requireValue(data[k], "缺少字段 " + k);
    for (let i = 0; i < size; i++) {
      const total = data.share0[i] + data.share1[i] + data.share2[i] + data.share3[i];
      if (Math.abs(total - 1) > 1e-5 || data.precip[i] < 0 || data.precip[i] > 1) {
        throw new Error("降水份额或范围异常 @" + i);
      }
    }
  }
  validate(groups, "lat lon area_km2 height_m territory_km2 land_frac main_frac main_area_km2 wall_m age plate layered density_at precip_mm temp_sea season_range_sea temp_winter temp_summer"+
    (natural?" nearest_km spacing_km separation geometry catchment_m3_year":""), count);
  validate(fields, "plate_id btype boundary_kernel conv_kernel age factor density storm_no_g q uplift conv eps continentality u v u_bg v_bg v_local obstacle land wake lat_eff band edges dphi lift", axis.rows * axis.width);
  const plates = new Set(fields.plate_id);
  for (let i = 0; i < count; i++) {
    if(natural) {
      const r=groups.separation[i], type=r<1?0:r<2?1:r<4?2:3;
      const volume=groups.area_km2[i]*groups.precip_mm[i]*1000;
      if(groups.nearest_km[i]<=0 || groups.spacing_km[i]<groups.nearest_km[i] || r<0 ||
        (type!==groups.geometry[i] && ![1,2,4].some(t=>Math.abs(r-t)<1e-6)) ||
        Math.abs(groups.catchment_m3_year[i]-volume)>volume*1e-5)
        throw Error("岛群 #"+i+" 间距、几何分类或毛集水潜力不符");
    }
    if (Math.abs(groups.lat[i]) > 90 || Math.abs(groups.lon[i]) > 180 || !plates.has(groups.plate[i]) ||
        groups.area_km2[i] <= 0 || groups.age[i] < 0 || groups.age[i] > 1 ||
        Math.abs(groups.precip_mm[i] - groups.precip[i] * head.precip_mm_ref[0]) > 0.001) {
      throw new Error("岛群 #" + i + " 的坐标、板块、面积、岛龄或年雨量异常");
    }
  }
  for (let i = 0; i < fields.band.length; i++) {
    if (fields.band[i] < 0 || fields.band[i] > 8 || fields.btype[i] < 0 || fields.btype[i] > 2)
      throw new Error("风带或边界分类异常 @" + i);
  }
  return {seed, count, cols, grids, head, groups, fields, axis, names, natural, plates: plates.size};
}

export const clamp = (value, min, max) => Math.min(max, Math.max(min, value));
export const wrap = (value, size) => (value % size + size) % size;
export const longitude = value => wrap(value + 180, 360) - 180;

export function nearest({axis}, lat, lon) {
  const {width, rows, lat0, lon0, dy, dx} = axis;
  const y = clamp(Math.round((lat - lat0) / dy), 0, rows - 1);
  return y * width + wrap(Math.round((lon - lon0) / dx), width);
}
