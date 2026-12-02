// SPDX-FileCopyrightText: Copyright (c) 2023-2026 Ingo Wald
// SPDX-License-Identifier: Apache-2.0

/*! converts a tachyon scene file (e.g., as exported by VMD) into
    hayStack's binary .vmdmesh, .vmdspheres, and .vmdcyls files */

#include "hayStack/loader/TachyParser.h"
#include <fstream>
#include <iostream>

using namespace hs;

template<typename T>
void write(std::ofstream &out,
           const std::vector<T> &v)
{
  size_t count = v.size();
  out.write((const char *)&count,sizeof(count));
  out.write((const char *)v.data(),count*sizeof(T));
}

void usage(const std::string &error)
{
  if (!error.empty())
    std::cerr << "Error: " << error << "\n\n";
  std::cout << "Usage: ./tachyParser inFile.tachy -o outFileBase\n"
            << "  writes outFileBase.vmdmesh, outFileBase.vmdspheres,"
            << " and outFileBase.vmdcyls" << std::endl;
  exit(error.empty() ? 0 : 1);
}

int main(int ac, char **av)
{
  std::string inFileName, outFileBase;
  for (int i=1;i<ac;i++) {
    std::string arg = av[i];
    if (arg[0] != '-')
      inFileName = arg;
    else if (arg == "-o" && i+1 < ac)
      outFileBase = av[++i];
    else if (arg == "-h" || arg == "--help")
      usage("");
    else
      usage("unrecognized cmdline arg "+arg);
  }
  if (inFileName.empty() || outFileBase.empty())
    usage("no input file or output base name specified");

  try {
    loader::tachy::Parser parser(inFileName);
    parser.parse();

    auto &mesh = *parser.mesh;
    auto &spheres = *parser.spheres;
    auto &cyls = *parser.cylinders;
    std::cout << "#tachyParser: parsed " << mesh.indices.size() << " triangles ("
              << mesh.vertices.size() << " vertices), "
              << spheres.origins.size() << " spheres, "
              << cyls.radii.size() << " cylinders" << std::endl;

    // the .vmdmesh format always has a normals array; VMDMesh loader
    // reads it as-is, so write it even if empty
    std::ofstream out_mesh(outFileBase+".vmdmesh",std::ios::binary);
    write(out_mesh,mesh.vertices);
    write(out_mesh,mesh.normals);
    write(out_mesh,mesh.colors);
    write(out_mesh,mesh.indices);

    std::ofstream out_spheres(outFileBase+".vmdspheres",std::ios::binary);
    write(out_spheres,spheres.origins);
    write(out_spheres,spheres.radii);
    write(out_spheres,spheres.colors);

    std::ofstream out_cyls(outFileBase+".vmdcyls",std::ios::binary);
    write(out_cyls,cyls.vertices);
    write(out_cyls,cyls.radii);
    write(out_cyls,cyls.colors);

    if (!out_mesh.good() || !out_spheres.good() || !out_cyls.good())
      throw std::runtime_error("error writing output files");
    std::cout << "#tachyParser: wrote " << outFileBase
              << ".{vmdmesh,vmdspheres,vmdcyls}" << std::endl;
  } catch (const std::exception &e) {
    std::cerr << "#tachyParser: " << e.what() << std::endl;
    return 1;
  }
  return 0;
}
