#pragma once
#include "runtime_helpers.hpp"
#include <cstring>
namespace special_dorm {
// Public blittable Unity value layouts; checked against the running CLR before copying.
struct MeshBoneWeight {float weights[4]{};int indices[4]{};};
class ReadableMesh {
 static Object* Buffer(Runtime& r,const std::string& type,std::size_t count,const void* bytes,std::size_t stride){
  auto* cls=r.Class(type);std::uint32_t alignment{};Require(r.Api().il2cpp_class_value_size(cls,&alignment)==stride,"Unity mesh value layout differs: "+type);auto* array=r.Array(cls,count);if(!count)return array;
  auto pinned=r.Enum("System.Runtime.InteropServices.GCHandleType","Pinned");auto* handle=r.Invoke(r.Method("System.Runtime.InteropServices.GCHandle","Alloc","@value",{"System.Object","System.Runtime.InteropServices.GCHandleType"},true),nullptr,{array,&pinned});
  try{auto address=r.Value<std::intptr_t>(Invoke(r,handle,"AddrOfPinnedObject","System.IntPtr"),"System.IntPtr");Require(address,"Managed mesh buffer pin failed");std::memcpy(reinterpret_cast<void*>(address),bytes,count*stride);Invoke(r,handle,"Free","System.Void");}
  catch(...){Invoke(r,handle,"Free","System.Void");throw;}return array;
 }
 static Object* Vectors(Runtime& r,const Json& data,int dimensions,const std::string& type){auto values=data.get<std::vector<std::vector<float>>>();std::vector<float> flat;flat.reserve(values.size()*dimensions);for(const auto& value:values){Require(value.size()>=dimensions,"Mesh vector channel differs");flat.insert(flat.end(),value.begin(),value.begin()+dimensions);}return Buffer(r,type,values.size(),flat.data(),sizeof(float)*dimensions);}
 static void BoneLayout(Runtime& r){for(auto [name,expected]:std::array<std::pair<const char*,std::intptr_t>,2>{{{"m_Weight0",0},{"m_BoneIndex0",16}}}){auto* field=r.String(name);auto actual=r.Value<std::intptr_t>(r.Invoke(r.Method("System.Runtime.InteropServices.Marshal","OffsetOf","System.IntPtr",{"System.Type","System.String"},true),nullptr,{r.SystemType("UnityEngine.BoneWeight"),field}),"System.IntPtr");Require(actual==expected,"Unity BoneWeight field layout differs");}}
 public:
 static void Positions(Runtime& r,Object* mesh,const std::vector<Vec3>& positions){Invoke(r,mesh,"set_vertices","System.Void",{"UnityEngine.Vector3[]"},{Buffer(r,"UnityEngine.Vector3",positions.size(),positions.data(),sizeof(Vec3))});}
 static Object* Weights(Runtime& r,const Json& weights,const Json& indices){BoneLayout(r);Require(weights.size()==indices.size(),"Mesh bone weight/index count differs");std::vector<MeshBoneWeight> values(weights.size());for(std::size_t i=0;i<values.size();++i){for(int j=0;j<4;++j){values[i].weights[j]=weights[i][j].get<float>();values[i].indices[j]=indices[i][j].get<int>();}}return Buffer(r,"UnityEngine.BoneWeight",values.size(),values.data(),sizeof(MeshBoneWeight));}
 static Object* RigidWeights(Runtime& r,std::size_t count){BoneLayout(r);std::vector<MeshBoneWeight> values(count);for(auto& value:values)value.weights[0]=1;return Buffer(r,"UnityEngine.BoneWeight",count,values.data(),sizeof(MeshBoneWeight));}
 static Object* Create(Runtime& r,Object* original,const Json& data,float normalOffset=0){auto* mesh=r.New("UnityEngine.Mesh");try{
  int count=static_cast<int>(data.at("vertices").size());Require(count>0,"Readable mesh vertices unavailable");if(count>65535){auto format=r.Enum("UnityEngine.Rendering.IndexFormat","UInt32");Invoke(r,mesh,"set_indexFormat","System.Void",{"UnityEngine.Rendering.IndexFormat"},{&format});}
  auto positions=data.at("vertices");if(normalOffset!=0)for(std::size_t i=0;i<positions.size();++i)for(int axis=0;axis<3;++axis)positions[i][axis]=positions[i][axis].get<float>()+normalOffset*data.at("normals")[i][axis].get<float>();
  Invoke(r,mesh,"set_vertices","System.Void",{"UnityEngine.Vector3[]"},{Vectors(r,positions,3,"UnityEngine.Vector3")});
  if(!data.at("normals").empty())Invoke(r,mesh,"set_normals","System.Void",{"UnityEngine.Vector3[]"},{Vectors(r,data.at("normals"),3,"UnityEngine.Vector3")});
  if(!data.at("tangents").empty())Invoke(r,mesh,"set_tangents","System.Void",{"UnityEngine.Vector4[]"},{Vectors(r,data.at("tangents"),4,"UnityEngine.Vector4")});
  if(!data.at("colors").empty())Invoke(r,mesh,"set_colors","System.Void",{"UnityEngine.Color[]"},{Vectors(r,data.at("colors"),4,"UnityEngine.Color")});
  for(const auto& uv:data.at("uv")){int channel=uv.at("channel"),dimensions=uv.at("dimension");Require(dimensions>=2&&dimensions<=4,"Unsupported mesh UV dimensions");auto type="UnityEngine.Vector"+std::to_string(dimensions);auto* array=Vectors(r,uv.at("values"),dimensions,type);auto* method=r.Method("UnityEngine.Mesh","SetUVs","System.Void",{"System.Int32",type+"[]"});r.Invoke(method,mesh,{&channel,array});}
  auto bind=data.at("bindposes").get<std::vector<std::array<float,16>>>();auto* poses=Buffer(r,"UnityEngine.Matrix4x4",bind.size(),bind.data(),64);Invoke(r,mesh,"set_bindposes","System.Void",{"UnityEngine.Matrix4x4[]"},{poses});Invoke(r,mesh,"set_boneWeights","System.Void",{"UnityEngine.BoneWeight[]"},{Weights(r,data.at("weights"),data.at("indices"))});
  for(const auto& shape:data.at("blendShapes")){std::array<std::vector<std::array<float,3>>,3> deltas;for(auto& d:deltas)d.resize(count);for(std::size_t i=0;i<shape.at("indices").size();++i){int index=shape.at("indices")[i];Require(index>=0&&index<count,"Blend-shape index differs");for(int channel=0;channel<3;++channel)deltas[channel][index]=shape.at(channel==0?"vertices":channel==1?"normals":"tangents")[i].get<std::array<float,3>>();}float weight=shape.at("weight");auto* vertices=Buffer(r,"UnityEngine.Vector3",count,deltas[0].data(),12);auto* normals=Buffer(r,"UnityEngine.Vector3",count,deltas[1].data(),12);auto* tangents=Buffer(r,"UnityEngine.Vector3",count,deltas[2].data(),12);Invoke(r,mesh,"AddBlendShapeFrame","System.Void",{"System.String","System.Single","UnityEngine.Vector3[]","UnityEngine.Vector3[]","UnityEngine.Vector3[]"},{r.String(shape.at("name").get<std::string>()),&weight,vertices,normals,tangents});}
  auto* bounds=Invoke(r,original,"get_bounds","UnityEngine.Bounds");Invoke(r,mesh,"set_bounds","System.Void",{"UnityEngine.Bounds"},{r.Api().v1.il2cpp_object_unbox(bounds)});Require(r.Value<int>(Invoke(r,mesh,"get_vertexCount","System.Int32"))==count,"Readable mesh upload failed");return mesh;
 }catch(...){r.Invoke(r.Method("UnityEngine.Object","Destroy","System.Void",{"UnityEngine.Object"},true),nullptr,{mesh});throw;}}
};
}
