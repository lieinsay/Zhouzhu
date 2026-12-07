"""湿带只碰到一个点、两侧水面错开或流向倒转时，不能报整段贯通。"""
import unittest
from section_velocity import section_velocity,shared_area
from types import SimpleNamespace

import numpy as np

from channel_sections import Z_MIN,Z_MAX
from lowflow_reach import ReachSurvey,section_widths,shared_span
from lowflow_history import daily_inflow
from river_geology import spill_exits
from storage_footprint import intersection
from through_flow_paths import Leg,common_path,deep_segments


class LowflowReachTest(unittest.TestCase):
    def test_footprint_clipping_preserves_bed_height(self):
        sample=np.array([[0.,0.,1.],[2.,0.,3.],[0.,2.,5.]])
        clipped=intersection(sample,np.array([[0.,0.],[0.,1.],[1.,1.],[1.,0.]]))
        np.testing.assert_allclose(clipped[:,2],1.+clipped[:,0]+2.*clipped[:,1])
        self.assertAlmostEqual(.5*abs(clipped[:,0]@np.roll(clipped[:,1],-1)-clipped[:,1]@np.roll(clipped[:,0],-1)),1.)

    def test_saddle_must_lead_outside_without_returning_through_the_pool(self):
        ground=np.array([5.,10.,10.,15.,3.,7.])
        edges=np.array([[0,1],[0,2],[0,3],[1,4],[2,5]])
        rim=np.array([False,False,False,False,True,False])
        self.assertEqual(spill_exits([0],10.,ground,edges,rim),[1])
        self.assertEqual(spill_exits([],10.,ground,edges,rim),[])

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


class SectionVelocityTest(unittest.TestCase):
    def test_common_wet_area_and_counterflow(self):
        self.assertAlmostEqual(shared_area(4.,(0.,2.),(2.,0.)),2.)
        self.assertAlmostEqual(shared_area(2.,(-1.,1.),(-1.,1.)),.5)
        readings=section_velocity([(0,4,0,0,0,2,2,0,1.),(4,6,0,0,-1,1,-1,1,-.25),
                                   (6,7,0,0,1,1,-1,-1,.01)])
        self.assertEqual(readings["east"]["normal_velocity_m_s"],.5)
        self.assertEqual(readings["west"]["normal_velocity_m_s"],.5)
        self.assertEqual(readings["east"]["unjoined_q_m3s"],.01)


class RiverPoolTest(unittest.TestCase):
    def test_through_pool_has_two_open_arms_and_excludes_independent_lakes(self):
        def leg(i,h,kind,large=False):
            p=(np.array([10.*i,100.,0.]),h,((i,0,1,0.),))
            q=(np.array([10.*(i+1),100.,0.]),h,((i,0,1,1.),))
            return Leg(p,q,10.,((kind,-np.inf,large),),True,i,.4,i,((i,1.),(i+1,1.)))
        path=dict(legs=[leg(0,.5,1),leg(1,3.5,4),leg(2,3.5,4),leg(3,.5,1)])
        pool,=deep_segments(path,3.)
        self.assertTrue(pool["river_pool"])
        self.assertEqual((pool["end_to_end_m"],pool["retained_m"],pool["cells"]),(20.,20.,2))
        path["legs"][2]=leg(2,3.5,2,True)
        self.assertFalse(any(s["river_pool"] for s in deep_segments(path,3.)))
        path["legs"][2]=leg(2,3.5,4)
        dep=np.array([[.5]*3,[3.5]*3,[.12]*3,[.5]*3]);q=np.ones(5)
        surface=dict(depth=dep,kind=[1,4,4,1],body=[-1,0,0,-1],lakes=np.array([[0.,500.]]),
                     lake_area_m2=80000.,spill=np.full(4,-np.inf))
        checked=common_path(path,[(surface,dict(moment_flow=q))])
        self.assertFalse(any(s["river_pool"] for s in deep_segments(checked,3.)))


if __name__=="__main__":unittest.main()
