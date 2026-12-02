// SPDX-FileCopyrightText: Copyright (c) 2023-2026 Ingo Wald
// SPDX-License-Identifier: Apache-2.0

#include "hayStack/loader/TachyContent.h"
#include "hayStack/loader/TachyParser.h"

namespace hs {
  namespace loader {


    TachyContent::TachyContent(const ResourceSpecifier &data)
      : data(data),
        fileSize(getFileSize(data.where))
    {}

    void TachyContent::create(DataLoader *loader,
                              const ResourceSpecifier &dataURL)
    {
      if (dataURL.numParts > 1)
        throw std::runtime_error("#hs.tachy: cannot split tachy files into multiple parts (yet)");
      loader->addContent(new TachyContent(dataURL));
    }

    void TachyContent::executeLoad(OnePartition &dataGroup)
    {
      tachy::Parser parser(data.where);
      parser.parse();

      std::cout << "#hs.tachy: loaded '" << data.where << "': "
                << prettyNumber(parser.mesh->indices.size()) << " triangles, "
                << prettyNumber(parser.spheres->origins.size()) << " spheres, "
                << prettyNumber(parser.cylinders->radii.size()) << " cylinders"
                << std::endl;

      if (!parser.mesh->indices.empty()) {
        parser.mesh->material = mini::Matte::create();
        dataGroup.triangleMeshes.push_back(parser.mesh);
      }
      if (!parser.spheres->origins.empty()) {
        parser.spheres->material = mini::Matte::create();
        dataGroup.sphereSets.push_back(parser.spheres);
      }
      if (!parser.cylinders->radii.empty()) {
        // per-cylinder colors and radii; empty 'indices' means
        // implicit (0,1),(2,3),... vertex pairs
        parser.cylinders->colorPerVertex  = false;
        parser.cylinders->radiusPerVertex = false;
        parser.cylinders->material = mini::Matte::create();
        dataGroup.cylinderSets.push_back(parser.cylinders);
      }
    }

  }
}
