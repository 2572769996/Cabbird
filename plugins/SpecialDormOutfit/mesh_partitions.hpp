#pragma once
#include "display_retarget.hpp"
#include "readable_mesh.hpp"
#include <functional>
namespace special_dorm {
// Own private mesh/renderer partitions; a rigid accessory gets its own bone palette.
// Shared meshes, original skin weights, materials and native asset files stay intact.
class MeshPartitions {
    using Ref=ManagedRef;
 struct Part {Ref mesh,go,renderer,head,root,bake;Matrix bind,firstHead;std::vector<std::pair<int,Vec3>> samples;std::size_t frames{};float maximumError{},headMotion{};bool logged{};};
 struct SkinPoint {Vec3 position,normal;std::array<int,4> bones;std::array<float,4> weights;std::vector<Vec3> shapes;};
 struct ContactVertex {int index;SkinPoint cloth;std::array<SkinPoint,3> skin;std::array<float,3> bary;float margin;};
 struct Contact {Ref renderer,mesh,body;std::map<int,Ref> bones;std::vector<Matrix> binds;std::vector<Vec3> positions;std::vector<ContactVertex> vertices;int bodyShapes{},clothShapes{};bool changed{};};
 struct Entry {Ref renderer,original,keep,originalBones;std::vector<Part> parts;std::vector<Contact> contacts;};std::map<int,Entry> entries_;
 std::chrono::steady_clock::time_point nextProbe_{};
 static Object* Clone(Runtime& r,Object* o){return r.Invoke(r.Method("UnityEngine.Object","Instantiate","UnityEngine.Object",{"UnityEngine.Object"},true),nullptr,{o});}
 static void Destroy(Runtime& r,Object* o){if(Alive(r,o))r.Invoke(r.Method("UnityEngine.Object","Destroy","System.Void",{"UnityEngine.Object"},true),nullptr,{o});}
 static Matrix World(Runtime& r,Object* o){return r.Value<Matrix>(Invoke(r,o,"get_localToWorldMatrix","UnityEngine.Matrix4x4"),"UnityEngine.Matrix4x4");}
 static void Release(Runtime& r,Entry& e){auto* renderer=e.renderer.Get(r);
  if(Alive(r,renderer)&&Invoke(r,renderer,"get_sharedMesh","UnityEngine.Mesh")==e.keep.Get(r)){
   Invoke(r,renderer,"set_sharedMesh","System.Void",{"UnityEngine.Mesh"},{e.original.Get(r)});
   if(e.originalBones.h)Invoke(r,renderer,"set_bones","System.Void",{"UnityEngine.Transform[]"},{e.originalBones.Get(r)});
  }
  for(auto& p:e.parts){auto* go=p.go.Get(r);if(Alive(r,go)){bool no=false;Invoke(r,go,"SetActive","System.Void",{"System.Boolean"},{&no});Destroy(r,go);}Destroy(r,p.mesh.Get(r));Destroy(r,p.bake.Get(r));}
  Destroy(r,e.keep.Get(r));
 }
 static void Triangles(Runtime& r,Object* mesh,const Json& values){auto indices=values.get<std::vector<int>>();auto* array=r.Array(r.Class("System.Int32"),indices.size());auto pointer=reinterpret_cast<std::intptr_t>(indices.data());int zero=0,count=static_cast<int>(indices.size());
  r.Invoke(r.Method("System.Runtime.InteropServices.Marshal","Copy","System.Void",{"System.IntPtr","System.Int32[]","System.Int32","System.Int32"},true),nullptr,{&pointer,array,&zero,&count});
  Invoke(r,mesh,"SetTriangles","System.Void",{"System.Int32[]","System.Int32"},{array,&zero});
  Require(r.Value<std::uint32_t>(Invoke(r,mesh,"GetIndexCount","System.UInt32",{"System.Int32"},{&zero}))==indices.size(),"Mesh partition index write was rejected");
 }
 static void Fill(Runtime& r,Object* array,Object* value,int count){auto* method=r.Method("System.Array","SetValue","System.Void",{"System.Object","System.Int32"});for(int i=0;i<count;++i)r.Invoke(method,array,{value,&i});}
 static Object* Bone(Runtime& r,Object* avatar,const std::string& name){auto* data=Invoke(r,avatar,"get_bone","Lens.Gameplay.Managers.CostumeChangeManager.BoneSerializeData");auto* list=r.NewGeneric("System.Collections.Generic.List`1",{"UnityEngine.Transform"});Invoke(r,data,"GetAllBonesNoAlloc","System.Void",{"System.Collections.Generic.List<UnityEngine.Transform>"},{list});
  Object* found{};for(auto* bone:r.Items(list,2048))if(r.View().ReadString(Invoke(r,bone,"get_name","System.String")).value_or("")==name){Require(!found,"Accessory head bone is ambiguous");found=bone;}Require(found,"Accessory head bone is unavailable");return found;
 }
 static Object* Palette(Runtime& r,Object* avatar,const Json& names){
  auto* data=Invoke(r,avatar,"get_bone","Lens.Gameplay.Managers.CostumeChangeManager.BoneSerializeData");auto* list=r.NewGeneric("System.Collections.Generic.List`1",{"UnityEngine.Transform"});Invoke(r,data,"GetAllBonesNoAlloc","System.Void",{"System.Collections.Generic.List<UnityEngine.Transform>"},{list});
  std::map<std::string,Object*> bones;std::set<std::string> ambiguous;for(auto* bone:r.Items(list,2048)){auto name=r.View().ReadString(Invoke(r,bone,"get_name","System.String")).value_or("");auto [it,added]=bones.emplace(name,bone);if(!added&&it->second!=bone)ambiguous.insert(name);}
  auto* result=r.Array(r.Class("UnityEngine.Transform"),names.size());auto* set=r.Method("System.Array","SetValue","System.Void",{"System.Object","System.Int32"});
  for(int i=0;i<static_cast<int>(names.size());++i){auto name=names.at(i).get<std::string>();Require(bones.contains(name)&&!ambiguous.contains(name),"Fitted garment bone unavailable or ambiguous: "+name);r.Invoke(set,result,{bones.at(name),&i});}return result;
 }
 using Shapes=std::vector<std::map<int,Vec3>>;
 static Vec3 Vector(const Json& v){return {v.at(0).get<float>(),v.at(1).get<float>(),v.at(2).get<float>()};}
 static Shapes ShapeData(const Json& data){Shapes result;for(const auto& shape:data.at("blendShapes")){std::map<int,Vec3> points;for(std::size_t i=0;i<shape.at("indices").size();++i)points.emplace(shape.at("indices").at(i).get<int>(),Vector(shape.at("vertices").at(i)));result.push_back(std::move(points));}return result;}
 static SkinPoint PointData(const Json& data,int index,const Shapes& shapes,const std::vector<int>& remap){
  SkinPoint point{Vector(data.at("vertices").at(index)),Vector(data.at("normals").at(index)),data.at("indices").at(index).get<std::array<int,4>>(),data.at("weights").at(index).get<std::array<float,4>>(),{}};
  for(int k=0;k<4;++k)if(point.weights[k]>0){Require(point.bones[k]>=0&&point.bones[k]<static_cast<int>(remap.size())&&remap[point.bones[k]]>=0,"Torso contact palette differs from native skin");point.bones[k]=remap[point.bones[k]];}
  for(const auto& shape:shapes){auto it=shape.find(index);point.shapes.push_back(it==shape.end()?Vec3{}:it->second);}return point;
 }
 static Contact BuildContact(Runtime& r,Object* renderer,Object* mesh,Object* body,const Json& data,const Json& skin,const Json& fitting){
  Contact c;c.renderer=Ref(r,renderer);c.mesh=Ref(r,mesh);c.body=Ref(r,body);for(const auto& v:data.at("vertices"))c.positions.push_back(Vector(v));
  auto bones=r.Items(Invoke(r,body,"get_bones","UnityEngine.Transform[]"),2048),clothBones=r.Items(Invoke(r,renderer,"get_bones","UnityEngine.Transform[]"),2048);Require(bones.size()==skin.at("bindposes").size(),"Torso skin palette count differs");std::map<Object*,int> lookup;
  std::vector<int> identity,remap;for(int i=0;i<static_cast<int>(bones.size());++i){lookup[bones[i]]=i;identity.push_back(i);Matrix m;auto b=skin.at("bindposes").at(i).get<std::array<float,16>>();std::copy(b.begin(),b.end(),m.v);c.binds.push_back(m);}for(auto* bone:clothBones){auto it=lookup.find(bone);remap.push_back(it==lookup.end()?-1:it->second);}
  auto skinShapes=ShapeData(skin),clothShapes=ShapeData(data);c.bodyShapes=static_cast<int>(skinShapes.size());c.clothShapes=static_cast<int>(clothShapes.size());std::set<int> used;
  for(std::size_t i=0;i<fitting.at("indices").size();++i){ContactVertex v{};v.index=fitting.at("indices").at(i).get<int>();v.cloth=PointData(data,v.index,clothShapes,remap);auto tri=fitting.at("skinTriangles").at(i).get<std::array<int,3>>();v.bary=fitting.at("barycentric").at(i).get<std::array<float,3>>();v.margin=v.cloth.position.y<1.32f?.0035f:.0025f;if(fitting.value("decoration",false))v.margin+=.001f;
   for(int k=0;k<3;++k)v.skin[k]=PointData(skin,tri[k],skinShapes,identity);
   auto collect=[&](const SkinPoint& p){for(int k=0;k<4;++k)if(p.weights[k]>0)used.insert(p.bones[k]);};collect(v.cloth);for(const auto& p:v.skin)collect(p);c.vertices.push_back(std::move(v));
  }
  for(int index:used)c.bones.emplace(index,Ref(r,bones.at(index)));return c;
 }
 static Vec3 Shaped(const SkinPoint& p,const std::vector<float>& weights){auto v=p.position;for(std::size_t i=0;i<weights.size();++i)v=garment_math::Add(v,garment_math::Scale(p.shapes[i],weights[i]/100.f));return v;}
 static Matrix Blend(const SkinPoint& p,const std::vector<Matrix>& matrices){Matrix m;for(int k=0;k<4;++k)if(p.weights[k]>0)for(int j=0;j<16;++j)m.v[j]+=matrices.at(p.bones[k]).v[j]*p.weights[k];return m;}
 static void ContactPose(Runtime& r,Contact& c,std::map<Object*,Matrix>& world){
  using namespace garment_math;auto* renderer=c.renderer.Get(r);auto* body=c.body.Get(r);if(!Alive(r,renderer)||!Alive(r,body)||Invoke(r,renderer,"get_sharedMesh","UnityEngine.Mesh")!=c.mesh.Get(r))return;auto* go=Invoke(r,renderer,"get_gameObject","UnityEngine.GameObject");if(!r.Value<bool>(Invoke(r,go,"get_activeInHierarchy","System.Boolean")))return;
  std::vector<Matrix> matrices(c.binds.size());for(auto& [i,ref]:c.bones){auto* bone=ref.Get(r);auto it=world.find(bone);if(it==world.end())it=world.emplace(bone,World(r,bone)).first;matrices[i]=Multiply(it->second,c.binds[i]);}
  auto weights=[&](Object* source,int count){std::vector<float> result;for(int i=0;i<count;++i)result.push_back(r.Value<float>(Invoke(r,source,"GetBlendShapeWeight","System.Single",{"System.Int32"},{&i})));return result;};auto skinWeights=weights(body,c.bodyShapes),clothWeights=weights(renderer,c.clothShapes);auto positions=c.positions;bool changed=false;
  for(const auto& v:c.vertices){std::array<Vec3,3> skin;Vec3 guide{};for(int k=0;k<3;++k){auto m=Blend(v.skin[k],matrices);skin[k]=Point(m,Shaped(v.skin[k],skinWeights));guide=Add(guide,Scale(Point(m,v.skin[k].normal,0),v.bary[k]));}auto m=Blend(v.cloth,matrices);auto shaped=Shaped(v.cloth,clothWeights);auto current=Point(m,shaped);auto push=SurfaceCorrection(current,skin[0],skin[1],skin[2],guide,v.margin);
   if(Dot(push,push)>1e-12f){positions[v.index]=Sub(Point(Inverse(m),Add(current,push)),Sub(shaped,v.cloth.position));changed=true;}
  }
  if(changed||c.changed)ReadableMesh::Positions(r,c.mesh.Get(r),positions);c.changed=changed;
 }
 static void Rigid(Runtime& r,Part& p,Object* avatar,Object* originalRenderer,const Json& spec){auto* head=Bone(r,avatar,spec.at("rigidBone").get<std::string>());auto* root=Invoke(r,avatar,"get_transform","UnityEngine.Transform");auto inverseRoot=Inverse(World(r,root));Matrix nativeBind;bool found=false;
  auto* go=Invoke(r,avatar,"get_gameObject","UnityEngine.GameObject");bool inactive=true;
  auto* renderers=Invoke(r,go,"GetComponentsInChildren","UnityEngine.Component[]",{"System.Type","System.Boolean"},{r.SystemType("UnityEngine.SkinnedMeshRenderer"),&inactive});
  for(auto* body:r.Items(renderers,128)){if(r.View().ReadString(Invoke(r,body,"get_name","System.String")).value_or("")!="mesh_cloth")continue;
   auto* mesh=Invoke(r,body,"get_sharedMesh","UnityEngine.Mesh");auto bones=r.Items(Invoke(r,body,"get_bones","UnityEngine.Transform[]"),2048),binds=r.Items(Invoke(r,mesh,"get_bindposes","UnityEngine.Matrix4x4[]"),2048);Require(bones.size()==binds.size(),"Body bind reference count differs");
   for(std::size_t i=0;i<bones.size();++i)if(bones[i]==head){nativeBind=Multiply(r.Value<Matrix>(binds[i],"UnityEngine.Matrix4x4"),Multiply(Inverse(Multiply(inverseRoot,World(r,Invoke(r,body,"get_transform","UnityEngine.Transform")))),Multiply(inverseRoot,World(r,Invoke(r,originalRenderer,"get_transform","UnityEngine.Transform")))));found=true;break;}
   if(found)break;
  }
  Require(found,"Native head skin reference unavailable");auto expected=spec.at("rigidBindpose").get<std::array<float,16>>();for(int i=0;i<16;++i)Require(std::abs(nativeBind.v[i]-expected[i])<.002f,"Native head bind reference differs from inspected mask");
  auto offset=spec.value("rigidClearance",std::array<float,3>{});auto shift=Matrix::Identity();for(int i=0;i<3;++i)shift.At(i,3)=offset[i];p.bind=Multiply(nativeBind,shift);
  int count=1;int vertexCount=r.Value<int>(Invoke(r,p.mesh.Get(r),"get_vertexCount","System.Int32"));Invoke(r,p.mesh.Get(r),"set_boneWeights","System.Void",{"UnityEngine.BoneWeight[]"},{ReadableMesh::RigidWeights(r,vertexCount)});
  auto* bones=r.Array(r.Class("UnityEngine.Transform"),count);Fill(r,bones,head,count);auto* poses=r.Array(r.Class("UnityEngine.Matrix4x4"),count);Fill(r,poses,r.Box(p.bind,"UnityEngine.Matrix4x4"),count);
  Invoke(r,p.mesh.Get(r),"set_bindposes","System.Void",{"UnityEngine.Matrix4x4[]"},{poses});Invoke(r,p.renderer.Get(r),"set_bones","System.Void",{"UnityEngine.Transform[]"},{bones});
  auto actualBones=r.Items(Invoke(r,p.renderer.Get(r),"get_bones","UnityEngine.Transform[]"),2048),actualPoses=r.Items(Invoke(r,p.mesh.Get(r),"get_bindposes","UnityEngine.Matrix4x4[]"),2048);Require(actualBones.size()==count&&actualPoses.size()==count,"Rigid mask palette write was rejected");
  for(int i=0;i<count;++i){Require(actualBones[i]==head,"Rigid mask still uses a cloth bone");auto m=r.Value<Matrix>(actualPoses[i],"UnityEngine.Matrix4x4");for(int j=0;j<16;++j)Require(std::abs(m.v[j]-p.bind.v[j])<1e-5f,"Rigid mask bind-pose write was rejected");}
  p.head=Ref(r,head);p.root=Ref(r,root);p.bake=Ref(r,r.New("UnityEngine.Mesh"));p.firstHead=Multiply(Inverse(World(r,root)),World(r,head));
  for(const auto& sample:spec.at("samples")){auto v=sample.at("position").get<std::array<float,3>>();p.samples.push_back({sample.at("index").get<int>(),{v[0],v[1],v[2]}});}
 }
 public:
 std::map<int,Json> profiles;std::string error;std::function<void(const std::string&)> log;
 std::size_t Count()const{return entries_.size();}
 void Clear(Runtime& r){for(auto& [id,e]:entries_)Release(r,e);entries_.clear();error.clear();}
 void Update(Runtime& r,const std::map<int,std::pair<Object*,int>>& displays,const std::function<void()>& beforeSplit){
  struct Wanted{Object* renderer;Object* avatar;const Json* rule;};std::map<int,Wanted> wanted;bool inactive=true;
  for(const auto& [slot,target]:displays)if(profiles.contains(target.second)&&Alive(r,target.first)){auto* go=Invoke(r,target.first,"get_gameObject","UnityEngine.GameObject");auto* list=Invoke(r,go,"GetComponentsInChildren","UnityEngine.Component[]",{"System.Type","System.Boolean"},{r.SystemType("UnityEngine.SkinnedMeshRenderer"),&inactive});
   for(auto* renderer:r.Items(list,128)){auto name=r.View().ReadString(Invoke(r,renderer,"get_name","System.String")).value_or("");for(const auto& rule:profiles.at(target.second).at("rules"))if(name==rule.at("sourceRenderer").get<std::string>())wanted[r.Value<int>(Invoke(r,renderer,"GetInstanceID","System.Int32"))]={renderer,target.first,&rule};}
  }
  for(auto it=entries_.begin();it!=entries_.end();){auto w=wanted.find(it->first);if(w!=wanted.end()&&w->second.renderer==it->second.renderer.Get(r)&&Invoke(r,w->second.renderer,"get_sharedMesh","UnityEngine.Mesh")==it->second.keep.Get(r)){++it;continue;}Release(r,it->second);it=entries_.erase(it);}
  error.clear();
  for(const auto& [id,w]:wanted)if(!entries_.contains(id)){Entry e;e.renderer=Ref(r,w.renderer);auto* original=Invoke(r,w.renderer,"get_sharedMesh","UnityEngine.Mesh");if(!Alive(r,original))continue;e.original=Ref(r,original);const auto& rule=*w.rule;
   try{int zero=0;Require(r.Value<int>(Invoke(r,original,"get_vertexCount","System.Int32"))==rule.at("vertexCount").get<int>()&&r.Value<int>(Invoke(r,original,"get_subMeshCount","System.Int32"))==1&&r.Value<std::uint32_t>(Invoke(r,original,"GetIndexCount","System.UInt32",{"System.Int32"},{&zero}))==rule.at("indexCount").get<std::uint32_t>(),"Active outfit mesh differs from inspected partition");
    beforeSplit();bool readable=r.Value<bool>(Invoke(r,original,"get_isReadable","System.Boolean"))&&rule.at("mesh").at("vertices").size()==static_cast<std::size_t>(rule.at("vertexCount").get<int>());e.keep=Ref(r,readable?Clone(r,original):ReadableMesh::Create(r,original,rule.at("mesh")));Triangles(r,e.keep.Get(r),rule.at("keep"));auto* parent=Invoke(r,Invoke(r,w.renderer,"get_transform","UnityEngine.Transform"),"get_parent","UnityEngine.Transform");bool keep=false;
    for(const auto& spec:rule.at("parts")){Part part;const auto& partData=spec.contains("mesh")?spec.at("mesh"):rule.at("mesh");part.mesh=Ref(r,readable&&!spec.contains("normalOffset")&&!spec.contains("mesh")?Clone(r,original):ReadableMesh::Create(r,original,partData,spec.value("normalOffset",0.f)));Triangles(r,part.mesh.Get(r),spec.at("indices"));auto* clone=r.Invoke(r.Method("UnityEngine.Object","Instantiate","UnityEngine.Object",{"UnityEngine.Object","UnityEngine.Transform","System.Boolean"},true),nullptr,{w.renderer,parent,&keep});part.renderer=Ref(r,clone);part.go=Ref(r,Invoke(r,clone,"get_gameObject","UnityEngine.GameObject"));e.parts.push_back(std::move(part));auto& p=e.parts.back();Invoke(r,p.go.Get(r),"set_name","System.Void",{"System.String"},{r.String(spec.at("renderer").get<std::string>())});Invoke(r,clone,"set_sharedMesh","System.Void",{"UnityEngine.Mesh"},{p.mesh.Get(r)});if(spec.contains("rigidBone"))Rigid(r,p,w.avatar,w.renderer,spec);}
    Invoke(r,w.renderer,"set_sharedMesh","System.Void",{"UnityEngine.Mesh"},{e.keep.Get(r)});
    if(rule.at("mesh").contains("boneNames")){e.originalBones=Ref(r,Invoke(r,w.renderer,"get_bones","UnityEngine.Transform[]"));Invoke(r,w.renderer,"set_bones","System.Void",{"UnityEngine.Transform[]"},{Palette(r,w.avatar,rule.at("mesh").at("boneNames"))});}
    const auto skin=std::find_if(wanted.begin(),wanted.end(),[&](const auto& row){return row.second.avatar==w.avatar&&row.second.rule->at("sourceRenderer")=="mesh_cloth";});
    if(rule.contains("fitting")){Require(skin!=wanted.end(),"Torso contact skin unavailable");e.contacts.push_back(BuildContact(r,w.renderer,e.keep.Get(r),skin->second.renderer,rule.at("mesh"),skin->second.rule->at("mesh"),rule.at("fitting")));}
    for(std::size_t i=0;i<e.parts.size();++i){const auto& spec=rule.at("parts").at(i);if(spec.contains("fitting")){Require(skin!=wanted.end(),"Torso decoration skin unavailable");e.contacts.push_back(BuildContact(r,e.parts[i].renderer.Get(r),e.parts[i].mesh.Get(r),skin->second.renderer,spec.contains("mesh")?spec.at("mesh"):rule.at("mesh"),skin->second.rule->at("mesh"),spec.at("fitting")));}}
    entries_.emplace(id,std::move(e));
   }catch(const std::exception& ex){Release(r,e);error=ex.what();if(log)log("Mesh partition: "+error);}
  }
 }
 void Verify(Runtime& r){
  // Split decorations retain the original renderer's animated blend-shape weights.
  for(auto& [id,e]:entries_)if(Alive(r,e.renderer.Get(r)))for(auto& p:e.parts)if(!p.head.h&&Alive(r,p.renderer.Get(r))){
   int count=r.Value<int>(Invoke(r,p.mesh.Get(r),"get_blendShapeCount","System.Int32"));for(int index=0;index<count;++index){float weight=r.Value<float>(Invoke(r,e.renderer.Get(r),"GetBlendShapeWeight","System.Single",{"System.Int32"},{&index}));Invoke(r,p.renderer.Get(r),"SetBlendShapeWeight","System.Void",{"System.Int32","System.Single"},{&index,&weight});}
  }
  std::map<Object*,Matrix> world;for(auto& [id,e]:entries_)for(auto& contact:e.contacts)try{ContactPose(r,contact,world);}catch(const std::exception& ex){error=ex.what();}
  const auto now=std::chrono::steady_clock::now();if(now<nextProbe_)return;nextProbe_=now+std::chrono::milliseconds(200);
  using namespace garment_math;
  for(auto& [id,e]:entries_)for(auto& p:e.parts)if(p.head.h&&Alive(r,p.renderer.Get(r))&&Alive(r,p.head.Get(r))){try{
   bool useScale=false;Invoke(r,p.renderer.Get(r),"BakeMesh","System.Void",{"UnityEngine.Mesh","System.Boolean"},{p.bake.Get(r),&useScale});auto* vertices=Invoke(r,p.bake.Get(r),"get_vertices","UnityEngine.Vector3[]");auto rendererWorld=World(r,Invoke(r,p.renderer.Get(r),"get_transform","UnityEngine.Transform")),headWorld=World(r,p.head.Get(r));auto expected=Multiply(headWorld,p.bind);float frameError=0;
   for(auto [index,position]:p.samples){auto* boxed=r.Invoke(r.Method("System.Array","GetValue","System.Object",{"System.Int32"}),vertices,{&index});auto actual=Point(rendererWorld,r.Value<Vec3>(boxed,"UnityEngine.Vector3")),desired=Point(expected,position),delta=Sub(actual,desired);frameError=std::max(frameError,std::sqrt(Dot(delta,delta)));}
   p.maximumError=std::max(p.maximumError,frameError);++p.frames;auto relative=Multiply(Inverse(World(r,p.root.Get(r))),headWorld);float trace=0;for(int i=0;i<3;++i)trace+=Dot(Normal({relative.At(0,i),relative.At(1,i),relative.At(2,i)}),Normal({p.firstHead.At(0,i),p.firstHead.At(1,i),p.firstHead.At(2,i)}));p.headMotion=std::max(p.headMotion,std::acos(std::clamp((trace-1)*.5f,-1.f,1.f))*57.29578f);
   if(frameError>.0005f){error="Rigid mask tracking exceeded 0.5 mm: "+std::to_string(frameError*1000)+" mm";if(!p.logged&&log){log(error);p.logged=true;}}
   else if(!p.logged&&p.frames>=30&&p.headMotion>=3){if(log)log("Rigid mask geometry verified: "+std::to_string(p.frames)+" samples, head motion "+std::to_string(p.headMotion)+" deg, maximum error "+std::to_string(p.maximumError*1000)+" mm; visual inspection still required");p.logged=true;}
  }catch(const std::exception& ex){error=ex.what();}}
 }
};
}
