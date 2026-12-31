// SPDX-FileCopyrightText: Copyright (c) 2023-2026 Ingo Wald
// SPDX-License-Identifier: Apache-2.0

#include "hayStack/loader/VTPContent.h"
#include "hayStack/loader/DataLoader.h"
#include "hayStack/TriangleMesh.h"

#if HS_VTK
#include <vtkVersion.h>
#include <vtkCellData.h>
#include <vtkDoubleArray.h>
#include <vtkFloatArray.h>
#include <vtkPoints.h>
#include <vtkPolyData.h>
#include <vtkPolyDataNormals.h>
#include <vtkPointData.h>
#include <vtkSmartPointer.h>
#include <vtkSphereSource.h>
#include <vtkXMLPolyDataReader.h>
#include <vtkGenericDataObjectReader.h>
#include <vtkPolyDataReader.h>
#include <vtkCellArray.h>
#include <vtkCellArrayIterator.h>
#endif

#include <cstring>
#include <fstream>
#include <limits>

namespace hs {
  namespace loader {
#if HS_VTK
    namespace vtp {
      void readPolyData(OnePartition &dataGroup,
                        const ResourceSpecifier &data,
                        vtkPolyData *poly)
      {
        const std::string requestedScalar=data.get("scalar","");
        const vtkIdType numPoints = poly->GetNumberOfPoints();
        if (numPoints == 0)
          throw std::runtime_error("no points found in vtk file "+data.where);
        if (numPoints > std::numeric_limits<int>::max())
          throw std::runtime_error("too many points in vtk file "+data.where);
        
        TriangleMesh::SP mesh = TriangleMesh::create();

        // ---- vertices ----
        mesh->vertices.resize(numPoints);
        for (vtkIdType i=0;i<numPoints;i++) {
          double p[3];
          poly->GetPoint(i,p);
          mesh->vertices[i] = vec3f((float)p[0],(float)p[1],(float)p[2]);
        }

        // ---- triangles; polygons get split into triangle fans ----
        // iterate the polys array directly: cell IDs also count verts
        // and lines, so cell #i isn't necessarily polygon #i
        auto polys = vtk::TakeSmartPointer(poly->GetPolys()->NewIterator());
        for (polys->GoToFirstCell();!polys->IsDoneWithTraversal();
             polys->GoToNextCell()) {
          vtkIdType numIDs;
          const vtkIdType *ids;
          polys->GetCurrentCell(numIDs,ids);
          for (vtkIdType i=0;i<numIDs;i++)
            if (ids[i] < 0 || ids[i] >= numPoints)
              throw std::runtime_error
                ("polygon vertex index out of range in "+data.where);
          for (vtkIdType i=2;i<numIDs;i++)
            mesh->indices.push_back(vec3i((int)ids[0],(int)ids[i-1],(int)ids[i]));
        }
        if (poly->GetNumberOfStrips() > 0)
          std::cerr << "#hs.vtp: WARNING - ignoring "
                    << poly->GetNumberOfStrips()
                    << " triangle strips (not supported)" << std::endl;
        if (mesh->indices.empty())
          throw std::runtime_error("no polygons found in vtk file "+data.where);

        // ---- normals ----
        vtkPointData *pointData = poly->GetPointData();
        vtkDataArray *normals = pointData->GetNormals();
        if (normals && normals->GetNumberOfTuples() == numPoints) {
          mesh->normals.resize(numPoints);
          for (vtkIdType i=0;i<numPoints;i++) {
            double n[3];
            normals->GetTuple(i,n);
            mesh->normals[i] = vec3f((float)n[0],(float)n[1],(float)n[2]);
          }
        }

        // ---- scalars: the requested one, or first single-component one ----
        vtkDataArray *scalarArray = nullptr;
        for (int i=0;i<pointData->GetNumberOfArrays();++i) {
          vtkDataArray *array = pointData->GetArray(i);
          // null for non-numeric arrays
          if (!array || array->GetNumberOfComponents() != 1) continue;
          const std::string name = array->GetName() ? array->GetName() : "";
          if (scalarArray || (requestedScalar != "" && name != requestedScalar)) {
            std::cout << "#hs.vtp:  - found (and skipped) scalar " << name
                      << std::endl;
            continue;
          }
          std::cout << "#hs.vtp: using per-vertex scalar '" << name << "'"
                    << std::endl;
          scalarArray = array;
        }
        if (requestedScalar != "" && !scalarArray) 
          throw std::runtime_error
            ("requested scalar '"+requestedScalar+"' not found"
             " (only single-component per-vertex scalars are supported)");
        if (scalarArray) {
          mesh->scalars.perVertex.resize(numPoints);
          for (vtkIdType i=0;i<numPoints;i++)
            mesh->scalars.perVertex[i] = (float)scalarArray->GetTuple1(i);
        } else if (poly->GetCellData()->GetNumberOfArrays() > 0)
          std::cerr << "#hs.vtp: WARNING - file has only per-cell scalars, "
                    << "which are not supported; not color mapping" << std::endl;

        mini::Matte::SP material = mini::Matte::create();
        material->reflectance = vec3f((float)M_PI * .6f);
        mesh->material = material;
        dataGroup.triangleMeshes.push_back(mesh);
        std::cout << "#hs.vtp: loaded " << mesh->vertices.size()
                  << " points and " << mesh->indices.size()
                  << " triangles from " << data.where << std::endl;
      }
    }
    
    void VTPContent::executeLoad(OnePartition &dataGroup)
    {
      if (endsWith(data.where,".vtp")) {
        std::cout << "#hs::vtp: file ends in .vtp, using vtk polydata reader"
                  << std::endl;
        vtkNew<vtkXMLPolyDataReader> reader;
        reader->SetFileName(data.where.c_str());
        reader->Update();
        vtkPolyData *poly = reader->GetOutput ();
        if (!poly)
          throw std::runtime_error("could not find polydata in vtp file");
        vtp::readPolyData(dataGroup,data,poly);
      } else {
        std::cout << "#hs::vtp: not a '.vtp' file, using vtk generic reader"
                  << std::endl;
        vtkNew<vtkGenericDataObjectReader> reader;
        reader->SetFileName(data.where.c_str());
        reader->Update();
        vtkPolyData *poly = reader->GetPolyDataOutput();
        if (!poly)
          throw std::runtime_error("could not find polydata in vtk reader result");
        vtp::readPolyData(dataGroup,data,poly);
      }
    }
    
    VTPContent::VTPContent(const ResourceSpecifier &data)
      : data(data),
        fileSize(getFileSize(data.where))
    {}
    
    std::string VTPContent::toString()
    { return "VTPContent: "+data.where; }
    
    size_t VTPContent::projectedSize()
    { return fileSize; }
    
#endif

    
    void VTPContent::create(DataLoader *loader,
                       const ResourceSpecifier &data)
    {
#if HS_VTK
      if (data.numParts > 1)
        throw std::runtime_error("cannot split vtp files yet");
      loader->addContent(new VTPContent(data));
#else
      throw std::runtime_error
        ("hs::VTPContent requires VTK support, but vtk isn't "
         "compiled into this version of haystack");
#endif
    }
    
  }
}
