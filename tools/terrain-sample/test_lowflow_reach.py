"""湿带只碰到一个点、两侧水面错开或流向倒转时，不能报整段贯通。"""
import unittest
from types import SimpleNamespace

import numpy as np

from channel_sections import Z_MIN,Z_MAX
from lowflow_reach import ReachSurvey,section_widths,shared_span
from lowflow_history import daily_inflow


class LowflowReachTest(unittest.TestCase):
    def test_budget_crosses_morning_checkpoint_once(self):
        def interval(start,day,seconds,stock,first,final):
            return dict(interval_start_day=start,calendar_day=day,seconds=seconds,day_seconds=86400.,
                        ground={"initial":stock},daily_region=[[final,first,0.,0.,0.,0.,0.,0.]])
        rows=[interval(49.,49,27000.,10.,2.,12.),interval(49.3125,50,0.,12.,3.,15.)]
        day,=daily_inflow(rows,49)
        self.assertEqual((day["initial"],day["input"],day["final"]),(10.,5.,15.))

    def test_width_and_two_sided_depth(self):
        # Opposite slopes reach their deepest common point inside the edge.
        self.assertEqual(shared_span((1.,0.),(0.,1.),.5),(.5,.5))
        rows=[[0.,10.,0.,0.,1.,0.,0.,1.,1.],[10.,20.,0.,0.,0.,1.,0.,1.,1.]]
        cut=section_widths(rows)
        self.assertEqual(cut["max_depth_m"],1.)
        self.assertAlmostEqual(cut["longest_wet_m"]["0.01"],9.9)
        self.assertEqual(section_widths(rows[:1])["max_depth_m"],.5)

    def test_signed_connection(self):
        xyz=np.asarray([[x,0.,z] for x in (23700.,23800.,23900.,24000.,24100.) for z in (Z_MIN,Z_MAX)])
        tri=[]
        for i in range(4):
            a=2*i
            tri.extend(([a,a+2,a+3,i],[a,a+3,a+1,i]))
        faces=np.asarray([[i-1,i,2*i,2*i+1] for i in (1,2,3)])
        cuts={23700+100*i:([i-1],None,[1.],[[(2*(i-1),1,2),(2*i+1,0,2)]]) for i in (1,2,3)}
        sample=ReachSurvey(dict(xyz=xyz,triangles=np.asarray(tri),faces=faces),SimpleNamespace(cuts=cuts))
        depth=np.ones((8,3))
        def path(q):return sample.observe(depth,np.asarray(q,float),{"sections":{}})["routes"]["0.01"]
        self.assertEqual(path([1,1,1]),dict(east=True,west=False))
        self.assertEqual(path([-1,-1,-1]),dict(east=False,west=True))
        self.assertEqual(path([1,-1,1]),dict(east=False,west=False))
        section={"profile":[[Z_MIN,Z_MAX,0.,0.,1.,1.,1.,1.,1.]],"east_m3s":1.,"west_m3s":0.}
        measured={"sections":{"23900":section}}
        through=sample.observe(depth,np.ones(3),measured)["sections"]["23900"]["through"]
        self.assertEqual(through["east"]["longest_wet_m"]["0.3"],Z_MAX-Z_MIN)
        self.assertEqual(through["west"]["longest_wet_m"]["0.3"],0.)
        blocked=sample.observe(depth,np.array([1.,-1.,1.]),measured)["sections"]["23900"]
        self.assertEqual(blocked["longest_wet_m"]["0.01"],Z_MAX-Z_MIN)
        self.assertEqual(blocked["through"]["east"]["longest_wet_m"]["0.01"],0.)
        depth[2,:]=0.
        self.assertFalse(path([1,1,1])["east"])


if __name__=="__main__":unittest.main()
