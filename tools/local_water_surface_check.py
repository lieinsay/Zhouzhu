"""从已发布的顶点独立复核各单元水量和原本相通的湿边。"""
import numpy as np


def check_surface(state, head, volume, faces):
    tri = state['triangles']
    vertices = faces[:, 2:14].reshape(-1, 3, 4)
    a, b, c = np.sort(vertices[:, :, 3]-vertices[:, :, 2], axis=1).T
    mean = np.maximum(0., (a+b+c)/3.)
    single = (c>0)&(b<=0)
    mean[single] = c[single]/3 * (c[single]/(c[single]-a[single])) * (c[single]/(c[single]-b[single]))
    two = (a<0)&(b>0)
    t = c[two]/(c[two]-a[two])
    u = b[two]/(b[two]-a[two])
    mean[two] = (t*(b[two]+c[two])+(1.-t)*u*b[two])/3.
    recovered = np.bincount(tri[:,3],weights=state['triangle_area']*mean,minlength=len(head))
    np.testing.assert_allclose(recovered, volume, rtol=1e-9, atol=1e-6)
    receipt = dict(maximum_control_volume_error_m3=float(np.max(abs(recovered-volume),initial=0.)),
                   protected_shared_edges=0, maximum_excess_step_m=0.)
    if not np.any(volume):
        return receipt
    # Join actual shared triangle edges irrespective of the local winding or
    # whether the solver split the original Cartesian control.
    ids = np.arange(3*len(tri)).reshape(-1,3)
    forward = tri[:,:3] < np.roll(tri[:,:3],-1,axis=1)
    first = np.where(forward,ids,np.roll(ids,-1,axis=1)).ravel()
    last = np.where(forward,np.roll(ids,-1,axis=1),ids).ravel()
    nodes = tri[:,:3].ravel()
    keys = nodes[first].astype(np.int64)*len(state['nodes'])+nodes[last]
    order = np.argsort(keys,kind='stable')
    pair = np.flatnonzero(keys[order[:-1]]==keys[order[1:]])
    left, right = order[pair], order[pair+1]
    ha, hb = head[tri[left//3,3]], head[tri[right//3,3]]
    flat = vertices.reshape(-1,4)
    bed0, bed1 = flat[first[left],2], flat[last[left],2]
    h = np.minimum(ha,hb)
    difference = abs(ha-hb)
    protected = h-np.minimum(bed0,bed1)>difference
    left,right=left[protected],right[protected]
    bed0,bed1,h,difference=bed0[protected],bed1[protected],h[protected],difference[protected]
    def interval(d0,d1):
        cross=np.divide(-d0,d1-d0,out=np.zeros_like(d0),where=d1!=d0)
        lo=np.where(d0>0,0.,cross)
        hi=np.where(d1>0,1.,cross)
        return lo,np.where(np.maximum(d0,d1)>0,hi,lo)
    lo,hi=interval(h-bed0,h-bed1)
    l0,l1=flat[first[left],3],flat[last[left],3]
    r0,r1=flat[first[right],3],flat[last[right],3]
    d0,d1=l0-r0,l1-r1
    excess=np.maximum(abs(d0+(d1-d0)*lo),abs(d0+(d1-d0)*hi))-difference
    roundoff=256*np.finfo(float).eps*np.maximum(1.,np.maximum(abs(h),abs(h+difference)))
    if np.any(excess>roundoff):
        raise ValueError(f'发布水面使原相通的湿边额外错开 {excess.max():.8g} 米')
    llo,lhi=interval(l0-bed0,l1-bed1);rlo,rhi=interval(r0-bed0,r1-bed1)
    if np.any(np.minimum(lhi,rhi)<=np.maximum(llo,rlo)):
        raise ValueError('发布的水面在原相通的湿边完全断开')
    receipt.update(protected_shared_edges=len(left),maximum_excess_step_m=float(np.max(excess,initial=0.)))
    return receipt
