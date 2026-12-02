"""按真实三角面的正水深和溢口裁出水域，画两版同范围俯视图。"""
import numpy as np
import matplotlib
matplotlib.use('Agg')
from matplotlib import pyplot as plt
from matplotlib.collections import PolyCollection
from matplotlib.patches import Patch


COLORS=['#bdc8c4','#1ab9b1','#487dc0','#9bb47b','#85a5c4']


def positive(poly,field):
    clipped=[]
    previous=poly[-1]
    for current in poly:
        a,b=previous[field],current[field]
        if (a>0)!=(b>0):clipped.append(previous+(current-previous)*(a/(a-b)))
        if b>0:clipped.append(current)
        previous=current
    return np.asarray(clipped)


class FormationFigure:
    def __init__(self,camera,corner):
        plt.rcParams['font.sans-serif']=['Microsoft YaHei','DejaVu Sans']
        plt.rcParams['axes.unicode_minus']=False
        self.fig,self.axes=plt.subplots(2,2,figsize=(10.4,6.7),gridspec_kw={'height_ratios':[1,1]})
        self.fig.subplots_adjust(left=.035,right=.985,bottom=.095,top=.86,wspace=.035,hspace=.19)
        self.fig.patch.set_facecolor('#faf9f5')
        self.fig.text(.035,.947,'同一场雨之后，原来那道直角还在吗？',weight='bold',size=17,color='#243b36')
        self.fig.text(.035,.905,'seed 42　·　6068 群 / 岛 1　·　第 85 天 07:30　·　两列使用相同坐标、比例和水面分类',size=10,color='#516762')
        self.corner=corner
        self.wide=np.array([23858.401698,-32380.246529])
        c,s=np.cos(camera['yaw']),np.sin(camera['yaw'])
        self.axes_xz=np.array([[c,-s],[-s,-c]])

    def add(self,column,topo,surface):
        xyz=topo['xyz'];tri=topo['triangles'][:,:3]
        local=(xyz[:,[0,2]]-self.wide)@self.axes_xz
        center=(self.corner-self.wide)@self.axes_xz
        for row,(anchor,width) in enumerate(((np.zeros(2),775.),(center,120.))):
            ax=self.axes[row,column];height=width*.49
            # Take an extra triangle ring at the map edges. Matplotlib clips
            # these polygons to exactly the displayed rectangle.
            keep=(np.abs(local-anchor)<np.array([width,height])*.5+120).all(axis=1)
            ids=np.flatnonzero(keep[tri].any(axis=1));points=xyz[tri[ids]]
            xy=local[tri[ids]]-anchor
            normals=np.cross(points[:,1]-points[:,0],points[:,2]-points[:,0])
            normals*=np.sign(normals[:,1,None]);normals/=np.linalg.norm(normals,axis=1)[:,None]
            light=np.array([-.36,.78,-.51]);shade=np.clip(.72+.27*(normals@light),.4,1.)
            ax.add_collection(PolyCollection(xy,facecolors=shade[:,None]*[.87,.84,.73],
                                            edgecolors='none',antialiaseds=False))
            wet_polys=[];colors=[]
            for j,i in enumerate(ids):
                d=surface['depth'][i]
                if max(d)<=0: continue
                spill=surface['spill'][i];p=points[j]
                headroom=spill-p[:,1] if np.isfinite(spill) else np.zeros(3)
                wet=positive(np.column_stack((xy[j],d,headroom)),2)
                if len(wet)<3: continue
                kind=int(surface['kind'][i])
                wet_polys.append(wet[:,:2]);colors.append(COLORS[kind])
                body=surface['body'][i]
                if body>=0 and kind not in (2,4) and np.isfinite(spill):
                    retained=positive(wet,3)
                    if len(retained)>=3:
                        wet_polys.append(retained[:,:2]);colors.append(COLORS[2 if surface['lakes'][body,1]>=surface['lake_area_m2'] else 4])
            ax.add_collection(PolyCollection(wet_polys,facecolors=colors,edgecolors='none',antialiaseds=False))
            x,y=center-anchor
            ax.scatter([x],[y],s=56,marker='+',linewidth=1.3,color='#152a2b',zorder=3)
            if row==0:
                from matplotlib.patches import Rectangle
                ax.add_patch(Rectangle((x-60,y-29.4),120,58.8,fill=False,linewidth=.9,color='#172a2d'))
            ax.set(xlim=(-width/2,width/2),ylim=(-height/2,height/2),aspect='equal')
            ax.set_xticks([]);ax.set_yticks([])
            for spine in ax.spines.values():spine.set_color('#d4d9cf')
            ax.set_title(('输土前' if column==0 else '坡面输土后')+'　/　'+('775 米原位范围' if row==0 else '120 米局部'),loc='left',fontsize=10)

    def save(self,path):
        handles=[Patch(color=COLORS[k],label=l) for k,l in ((2,'湖盆蓄水'),(4,'小型洼地'),(1,'河道流水'),(3,'坡面径流'),(0,'其他地表水'))]
        self.fig.legend(handles=handles,loc='lower left',bbox_to_anchor=(.032,.015),ncol=5,frameon=False,fontsize=9)
        self.fig.text(.865,.038,'＋ 原反馈直角',fontsize=9,color='#243b36')
        self.fig.savefig(path,dpi=145,facecolor=self.fig.get_facecolor())
        plt.close(self.fig)
