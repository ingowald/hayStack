// SPDX-FileCopyrightText: Copyright (c) 2023-2026 Ingo Wald
// SPDX-License-Identifier: Apache-2.0

#include "hayStack/loader/TachyContent.h"
#include <cstdio>
#include <cctype>

namespace hs {
  namespace loader {

    namespace tachy {

      typedef std::pair<std::string,int> Token;

      /*! simple whitespace-separated tokenizer over a (buffered)
          file; lines starting with '#' are treated as comments */
      struct Tokens {
        Tokens(const std::string &fileName)
          : fileName(fileName)
        {
          file = fopen(fileName.c_str(),"rb");
          if (!file)
            throw std::runtime_error("#hs.tachy: could not open '"+fileName+"'");
          buffer.resize(1<<24);
        }
        ~Tokens() { if (file) fclose(file); }

        void eat(const std::string &s)
        {
          if (peeks(0) != s)
            throw std::runtime_error("#hs.tachy: in line #"+std::to_string(peek(0).second)
                                     +": expected '" + s +
                                     "' but found '" + peeks(0) + "'");
          eat(1);
        }
        void eat(int num)
        {
          prefetch(num);
          peeked.erase(peeked.begin(),peeked.begin()+num);
        }
        Token get() { Token next = peek(0); eat(1); return next; }
        std::string gets() { return get().first; }
        std::string peeks(int ID=0) { return peek(ID).first; }
        Token peek(int ID=0) { prefetch(ID+1); return peeked[ID]; }

        float getf()
        {
          Token t = get();
          char *end = nullptr;
          float f = strtof(t.first.c_str(),&end);
          if (t.first.empty() || *end != 0)
            throw std::runtime_error("#hs.tachy: in line #"+std::to_string(t.second)
                                     +": expected float, found '"+t.first+"'");
          return f;
        }
        int geti()
        {
          Token t = get();
          char *end = nullptr;
          long i = strtol(t.first.c_str(),&end,10);
          if (t.first.empty() || *end != 0)
            throw std::runtime_error("#hs.tachy: in line #"+std::to_string(t.second)
                                     +": expected int, found '"+t.first+"'");
          return (int)i;
        }
        vec3f get3f() { vec3f v; v.x = getf(); v.y = getf(); v.z = getf(); return v; }
        vec3i get3i() { vec3i v; v.x = geti(); v.y = geti(); v.z = geti(); return v; }

        /*! skip all tokens up to and including the given one */
        void skipUntil(const std::string &end)
        {
          while (true) {
            Token skip = get();
            if (skip.first == end) return;
            if (skip.second < 0)
              throw std::runtime_error("#hs.tachy: unexpected end of file while looking for '"
                                       +end+"'");
          }
        }
      private:
        void prefetch(int howMany)
        {
          while ((int)peeked.size() < howMany)
            peeked.push_back(nextFromFile());
        }
        /*! returns next char, or -1 on EOF */
        inline int getc()
        {
          if (bufPos == bufEnd) {
            bufEnd = fread(buffer.data(),1,buffer.size(),file);
            bufPos = 0;
            if (bufEnd == 0) return -1;
          }
          return (unsigned char)buffer[bufPos++];
        }
        Token nextFromFile()
        {
          int c;
          // skip whitespace and comment lines
          while (true) {
            c = getc();
            if (c < 0) return {"",-1};
            if (c == '\n') { ++lineNo; atLineStart = true; continue; }
            if (isspace(c)) { atLineStart = false; continue; }
            if (c == '#' && atLineStart) {
              while ((c = getc()) >= 0 && c != '\n');
              if (c < 0) return {"",-1};
              ++lineNo;
              continue;
            }
            break;
          }
          atLineStart = false;
          Token token;
          token.second = lineNo;
          token.first.push_back((char)c);
          while (true) {
            c = getc();
            if (c < 0) break;
            if (c == '\n') { ++lineNo; atLineStart = true; break; }
            if (isspace(c)) break;
            token.first.push_back((char)c);
          }
          return token;
        }
        const std::string fileName;
        FILE  *file = nullptr;
        std::vector<char> buffer;
        size_t bufPos = 0, bufEnd = 0;
        int    lineNo = 1;
        bool   atLineStart = true;
        std::vector<Token> peeked;
      };

      struct Parser {
        Parser(const std::string &fileName) : tokens(fileName) {}

        vec3f readTexture()
        {
          // Texture
          //   Ambient 0 Diffuse 0.65 Specular 0 Opacity 1
          //   [Transmode R3D] [Outline 2 Outline_Width 0.45]
          //   Phong Plastic 0.5 Phong_size 40 Color 1 0 0 TexFunc 0
          tokens.eat("Texture");
          tokens.eat("Ambient");
          tokens.eat(1);
          tokens.eat("Diffuse");
          float diff = tokens.getf();
          tokens.eat("Specular");
          tokens.eat(1);
          tokens.eat("Opacity");
          tokens.eat(1);
          while (true) {
            std::string next = tokens.peeks();
            if (next == "Transmode")
              tokens.eat(2);
            else if (next == "Outline")
              tokens.eat(2);
            else if (next == "Outline_Width")
              tokens.eat(2);
            else
              break;
          }
          if (tokens.peeks() == "Phong") {
            tokens.eat("Phong");
            tokens.eat(1); // Plastic | Metal
            tokens.eat(1);
            tokens.eat("Phong_size");
            tokens.eat(1);
          }
          tokens.eat("Color");
          vec3f color = diff * tokens.get3f();
          tokens.eat("TexFunc");
          int texFunc = tokens.geti();
          if (texFunc != 0)
            throw std::runtime_error("#hs.tachy: texture functions (TexFunc "
                                     +std::to_string(texFunc)+") not supported");
          return color;
        }

        void readCylinder()
        {
          tokens.eat("FCylinder");
          tokens.eat("Base");
          vec3f base = tokens.get3f();
          tokens.eat("Apex");
          vec3f apex = tokens.get3f();
          tokens.eat("Rad");
          float rad = tokens.getf();
          vec3f color = readTexture();

          cylinders->vertices.push_back(base);
          cylinders->vertices.push_back(apex);
          cylinders->radii.push_back(rad);
          cylinders->colors.push_back(color);
        }

        void readSTri()
        {
          tokens.eat("STri");
          tokens.eat("V0"); vec3f v0 = tokens.get3f();
          tokens.eat("V1"); vec3f v1 = tokens.get3f();
          tokens.eat("V2"); vec3f v2 = tokens.get3f();
          tokens.eat("N0"); vec3f n0 = tokens.get3f();
          tokens.eat("N1"); vec3f n1 = tokens.get3f();
          tokens.eat("N2"); vec3f n2 = tokens.get3f();
          vec3f color = readTexture();

          int begin = (int)mesh->vertices.size();
          mesh->vertices.push_back(v0);
          mesh->vertices.push_back(v1);
          mesh->vertices.push_back(v2);
          mesh->normals.push_back(n0);
          mesh->normals.push_back(n1);
          mesh->normals.push_back(n2);
          mesh->colors.push_back(color);
          mesh->colors.push_back(color);
          mesh->colors.push_back(color);
          mesh->indices.push_back(vec3i(begin)+vec3i(0,1,2));
        }

        void readSphere()
        {
          tokens.eat("Sphere");
          tokens.eat("Center");
          vec3f center = tokens.get3f();
          tokens.eat("Rad");
          float rad = tokens.getf();
          vec3f color = readTexture();

          spheres->origins.push_back(center);
          spheres->radii.push_back(rad);
          spheres->colors.push_back(color);
        }

        /*! VertexArray, with per-vertex coords, and optional
            per-vertex normals and colors, followed by a texture, and
            any number of 'TriMesh' and/or 'TriStrip' index lists */
        void readVertexArray()
        {
          tokens.eat("VertexArray");
          tokens.eat("Numverts");
          int numVerts = tokens.geti();
          int begin = (int)mesh->vertices.size();

          tokens.eat("Coords");
          for (int i=0;i<numVerts;i++)
            mesh->vertices.push_back(tokens.get3f());

          bool haveNormals = false;
          if (tokens.peeks() == "Normals") {
            tokens.eat("Normals");
            for (int i=0;i<numVerts;i++)
              mesh->normals.push_back(tokens.get3f());
            haveNormals = true;
          }

          bool haveColors = false;
          if (tokens.peeks() == "Colors") {
            tokens.eat("Colors");
            for (int i=0;i<numVerts;i++)
              mesh->colors.push_back(tokens.get3f());
            haveColors = true;
          }

          vec3f texColor = readTexture();
          // (if some parts have normals and others don't, parse()
          // drops all normals at the end)
          (void)haveNormals;
          if (!haveColors)
            for (int i=0;i<numVerts;i++)
              mesh->colors.push_back(texColor);

          auto checkIndex = [&](int idx) {
            if (idx < 0 || idx >= numVerts)
              throw std::runtime_error("#hs.tachy: vertex index "+std::to_string(idx)
                                       +" out of range in vertex array of "
                                       +std::to_string(numVerts)+" vertices");
            return begin+idx;
          };

          while (true) {
            std::string next = tokens.peeks();
            if (next == "TriMesh") {
              tokens.eat("TriMesh");
              int numTris = tokens.geti();
              for (int i=0;i<numTris;i++) {
                vec3i t = tokens.get3i();
                mesh->indices.push_back(vec3i(checkIndex(t.x),
                                              checkIndex(t.y),
                                              checkIndex(t.z)));
              }
            } else if (next == "TriStrip") {
              tokens.eat("TriStrip");
              int numIndices = tokens.geti();
              strip.resize(numIndices);
              for (int i=0;i<numIndices;i++)
                strip[i] = checkIndex(tokens.geti());
              // same winding as tachyon: v0,v1,v2, then v2,v1,v3,
              // then v2,v3,v4, etc
              for (int i=0;i+2<numIndices;i++) {
                vec3i t = (i & 1)
                  ? vec3i(strip[i+1],strip[i],strip[i+2])
                  : vec3i(strip[i],strip[i+1],strip[i+2]);
                if (t.x == t.y || t.y == t.z || t.z == t.x)
                  continue;
                mesh->indices.push_back(t);
              }
            } else if (next == "End_VertexArray") {
              tokens.eat("End_VertexArray");
              break;
            } else {
              Token err = tokens.peek(0);
              throw std::runtime_error("#hs.tachy: un-recognized token '"+err.first
                                       +"' in vertex array, in line #"
                                       +std::to_string(err.second));
            }
          }
        }

        /*! Background_Gradient <type> followed by any of UpDir,
            TopVal, BottomVal, TopColor, BottomColor - all ignored */
        void skipBackgroundGradient()
        {
          tokens.eat("Background_Gradient");
          tokens.eat(1);
          while (true) {
            std::string next = tokens.peeks();
            if (next == "UpDir" || next == "TopColor" || next == "BottomColor")
              tokens.eat(4);
            else if (next == "TopVal" || next == "BottomVal")
              tokens.eat(2);
            else
              break;
          }
        }

        void parse()
        {
          tokens.eat("Begin_Scene");
          while (true) {
            std::string next = tokens.peeks();
            if (next == "Resolution") {
              tokens.eat(3);
            } else if (next == "Shader_Mode") {
              tokens.skipUntil("End_Shader_Mode");
            } else if (next == "Camera") {
              tokens.skipUntil("End_Camera");
            } else if (next == "Directional_Light") {
              tokens.eat("Directional_Light");
              tokens.eat("Direction");
              tokens.eat(3);
              tokens.eat("Color");
              tokens.eat(3);
            } else if (next == "Background") {
              tokens.eat("Background");
              tokens.eat(3);
            } else if (next == "Background_Gradient") {
              skipBackgroundGradient();
            } else if (next == "Fog") {
              tokens.eat("Fog");
              tokens.eat(1); // Exp2, Exp, Linear
              tokens.eat("Start");
              tokens.eat(1);
              tokens.eat("End");
              tokens.eat(1);
              tokens.eat("Density");
              tokens.eat(1);
              tokens.eat("Color");
              tokens.eat(3);
            } else if (next == "STri") {
              readSTri();
            } else if (next == "FCylinder") {
              readCylinder();
            } else if (next == "Sphere") {
              readSphere();
            } else if (next == "VertexArray") {
              readVertexArray();
            } else if (next == "End_Scene") {
              break;
            } else {
              Token err = tokens.peek(0);
              throw std::runtime_error("#hs.tachy: un-recognized token '"+err.first
                                       +"' in line #"+std::to_string(err.second));
            }
          }
          if (!mesh->normals.empty() && mesh->normals.size() != mesh->vertices.size())
            // some vertex arrays had normals, some didn't
            mesh->normals.clear();
        }

        Tokens             tokens;
        std::vector<int>   strip;
        Cylinders::SP      cylinders = Cylinders::create();
        SphereSet::SP      spheres   = SphereSet::create();
        TriangleMesh::SP   mesh      = TriangleMesh::create();
      };

    } // ::tachy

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
