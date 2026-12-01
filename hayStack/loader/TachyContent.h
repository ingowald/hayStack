// SPDX-FileCopyrightText: Copyright (c) 2023-2026 Ingo Wald
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include "hayStack/loader/LoadableContent.h"
#include "hayStack/loader/DataLoader.h"

namespace hs {
  namespace loader {

    /*! a tachyon/tachy scene file (as written by, e.g., VMD's tachyon
        exporter); loads all cylinders (FCylinder) into a single
        hs::Cylinders, all spheres into a single hs::SphereSet, and all
        triangles (STri and VertexArray/TriMesh) into a single
        hs::TriangleMesh */
    struct TachyContent : public DistributedContent {
      TachyContent(const ResourceSpecifier &data);

      static void create(DataLoader *loader,
                         const ResourceSpecifier &dataURL);

      std::string toString() override
      {
        return "Tachy{fileName="+data.where+", proj size "
          +prettyNumber(projectedSize())+"B}";
      }
      size_t projectedSize() override
      { return 2 * fileSize; }

      void   executeLoad(OnePartition &dataGroup) override;

      const ResourceSpecifier data;
      const size_t            fileSize;
    };

  }
}
