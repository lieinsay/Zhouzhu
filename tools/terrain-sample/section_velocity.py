"""在两侧水面都有水的原生过水边上积分断面，计算与边流量对应的法向平均流速。"""


def shared_area(length, left, right):
    """Integral of max(0, min(left, right)) for two affine depths on one face."""
    a,b=left
    c,d=right
    knots=[0.,1.]
    for first,last in ((a,b),(c,d),(a-c,b-d)):
        if first*last<0.:
            knots.append(first/(first-last))
    knots.sort()
    def depth(t):
        return max(0.,min(a+(b-a)*t,c+(d-c)*t))
    return length*sum((hi-lo)*(depth(lo)+depth(hi))*.5 for lo,hi in zip(knots,knots[1:]))


def section_velocity(profile):
    records={}
    for label,sign in (("east",1),("west",-1)):
        area=volume=unjoined=0.
        for z0,z1,_,_,a,b,c,d,q in profile:
            if sign*q<=0:
                continue
            wetted=shared_area(z1-z0,(a,b),(c,d))
            if wetted>0:
                area+=wetted
                volume+=sign*q
            else:
                unjoined+=sign*q
        records[label]=dict(shared_area_m2=area,joined_q_m3s=volume,unjoined_q_m3s=unjoined,
                            normal_velocity_m_s=volume/area if area>0 else None)
    return records
