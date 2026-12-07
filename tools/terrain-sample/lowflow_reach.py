"""在同一份原生床面与水头上量连续湿宽，并沿真实过水边检查河段是否贯通。"""
from collections import defaultdict, deque

import numpy as np

from channel_sections import EASTINGS, Z_MAX, Z_MIN, interval_above


DEPTHS_M = (.01, .30, .50, 1.)


def shared_span(left, right, level):
    a, b = interval_above(left[0] - level, left[1] - level)
    c, d = interval_above(right[0] - level, right[1] - level)
    return max(a, c), min(b, d)


def section_widths(profile, eligible=None, levels=DEPTHS_M):
    """A gap between two wet strips contributes no width, even at the same stage."""
    peak = 0.
    spans = {depth: [] for depth in levels}
    for i,(z0, z1, _, _, a, b, c, d, _) in enumerate(profile):
        if eligible is None or i in eligible[levels[0]]:
            peak = max(peak, min(a, c), min(b, d))
            if (a-c)*(b-d) < 0:
                t = (a-c)/((a-c)-(b-d))
                peak = max(peak, a+t*(b-a))
        for depth, strips in spans.items():
            if eligible is not None and i not in eligible[depth]:
                continue
            first, last = shared_span((a,b), (c,d), depth)
            if last <= first:
                continue
            lo = z0 + first*(z1-z0)
            hi = z0 + last*(z1-z0)
            # Separate strips which merely touch at a zero-width pinch.
            if strips and abs(strips[-1][1]-lo) < 1e-8 and strips[-1][2] and first == 0 and min(a,c) > depth:
                strips[-1][1:] = [hi, last == 1 and min(b,d) > depth]
            else:
                strips.append([lo, hi, last == 1 and min(b,d) > depth])
    band=max(spans[levels[0]],key=lambda strip:strip[1]-strip[0],default=None)
    return dict(max_depth_m=peak,band_1cm_z_m=None if band is None else band[:2],longest_wet_m={
        str(d): max((hi-lo for lo,hi,_ in strips), default=0.) for d,strips in spans.items()})


def reachable(adjacent, starts):
    pending = deque(starts)
    seen = set(starts)
    while pending:
        node = pending.popleft()
        for neighbour in adjacent.get(node, ()):
            if neighbour not in seen:
                seen.add(neighbour)
                pending.append(neighbour)
    return seen


class ReachSurvey:
    """Trace positive-width, directionally flowing contacts inside the measured rectangle."""
    levels=DEPTHS_M
    def __init__(self, topo, sections, levels=DEPTHS_M):
        self.levels=levels
        triangles = topo["triangles"]
        geometry = topo["xyz"][:, (0,2)][triangles[:, :3]]
        low, high = np.array([min(EASTINGS), Z_MIN]), np.array([max(EASTINGS), Z_MAX])
        mid = geometry.mean(axis=1)
        inside = np.all((mid > low) & (mid < high), axis=1)
        if not np.all((geometry[inside] >= low-1e-8) & (geometry[inside] <= high+1e-8)):
            raise ValueError("登记范围穿过原生三角形，无法在完整网边上实测")
        sides = defaultdict(list)
        for ti in np.flatnonzero(inside):
            for j,k in ((0,1),(1,2),(2,0)):
                u,v = triangles[ti, [j,k]]
                if u > v:
                    u,v,j,k = v,u,k,j
                sides[(u,v)].append((ti,j,k))
        self.internal = []
        self.contacts = []
        physical = {}
        for f,(a,b,u,v) in enumerate(topo["faces"]):
            if (min(u,v),max(u,v)) in sides:
                physical[(min(u,v),max(u,v))] = (f,a,b)
        for edge, pair in sides.items():
            if len(pair) == 1:
                continue
            if len(pair) != 2:
                raise ValueError("原生三角形的公共边不是两侧")
            l,r = pair
            if triangles[l[0],3] == triangles[r[0],3]:
                self.internal.append((l,r))
            else:
                f,a,b = physical[edge]
                if triangles[l[0],3] != a:
                    l,r = r,l
                if (triangles[l[0],3],triangles[r[0],3]) != (a,b):
                    raise ValueError("水力交换面与两侧三角形的归属不符")
                self.contacts.append((l,r,f))
        self.ends = {}
        self.gauges = {}
        for x,(face_ids,_,orientations,pairs) in sections.cuts.items():
            ordered=[]
            for f,sign,(l,r) in zip(face_ids,orientations,pairs,strict=True):
                west_cell=topo["faces"][f,0 if sign>0 else 1]
                if triangles[l[0],3]!=west_cell:l,r=r,l
                ordered.append((l,r,f,sign))
            self.gauges[x]=ordered
        for x in (int(min(EASTINGS)), int(max(EASTINGS))):
            ends = []
            face_ids, _, orientation, pairs = sections.cuts[x]
            for f, sign, pair in zip(face_ids, orientation, pairs, strict=True):
                adjacent = [t for t,j,k in pair if inside[t]]
                if len(adjacent) != 1:
                    raise ValueError("跨谷测线必须从一侧紧贴登记河段")
                ends.append((*pair, adjacent[0], f, sign))
            self.ends[x] = ends

    def observe(self, depths, flows, measurements):
        def wet(l, r, level):
            t,j,k = l
            s,u,v = r
            lo,hi = shared_span((depths[t,j],depths[t,k]), (depths[s,u],depths[s,v]), level)
            return hi > lo
        routes = {}
        levels=self.levels
        eligible={direction:{x:{d:set() for d in levels} for x in self.gauges} for direction in ("east","west")}
        for level in levels:
            graph = defaultdict(list)
            for l,r in self.internal:
                if wet(l,r,level):
                    graph[l[0]].append(r[0])
                    graph[r[0]].append(l[0])
            for l,r,f in self.contacts:
                if flows[f] and wet(l,r,level):
                    a,b = (l[0],r[0]) if flows[f] > 0 else (r[0],l[0])
                    graph[a].append(b)
            entering, leaving = {}, {}
            for x, edges in self.ends.items():
                entering[x], leaving[x] = set(), set()
                for l,r,ti,f,sign in edges:
                    q = sign*flows[f]
                    if q and wet(l,r,level):
                        inward = q > 0 if x == min(EASTINGS) else q < 0
                        (entering if inward else leaving)[x].add(ti)
            west,east = sorted(self.ends)
            reverse=defaultdict(list)
            for node,neighbours in graph.items():
                for other in neighbours:reverse[other].append(node)
            routes[str(level)]={}
            for direction,entry,exit_,sign in (("east",west,east,1),("west",east,west,-1)):
                arriving=reachable(graph,entering[entry])
                passes=bool(arriving & leaving[exit_])
                routes[str(level)][direction]=passes
                if not passes:continue
                exiting=reachable(reverse,leaving[exit_])
                for x,edges in self.gauges.items():
                    for i,(l,r,f,orientation) in enumerate(edges):
                        if sign*orientation*flows[f]<=0 or not wet(l,r,level):continue
                        a,b=(l[0],r[0]) if sign>0 else (r[0],l[0])
                        if (x==entry or a in arriving) and (x==exit_ or b in exiting):
                            eligible[direction][x][level].add(i)
        sections={}
        for x,cut in measurements["sections"].items():
            sections[x]=section_widths(cut["profile"],levels=levels) | dict(east_m3s=cut["east_m3s"],west_m3s=cut["west_m3s"])
            sections[x]["through"]={k:section_widths(cut["profile"],mask[int(x)],levels) for k,mask in eligible.items()}
        return dict(routes=routes,sections=sections)
