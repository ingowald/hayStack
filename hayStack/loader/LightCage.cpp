// SPDX-FileCopyrightText: Copyright (c) 2026++ Ingo Wald
// SPDX-License-Identifier: Apache-2.0

#include "hayStack/loader/LightCage.h"

namespace hs {
  namespace loader {

    /*! radiance that a viewer in the center of the light cage sees in
        the given direction (z is up); not normalized yet */
    static float lightCageRadiance(vec3f dir)
    {
      const float strip = 60.f, wall = .25f, floor = .1f;

      // the room is a box around the origin, find where we hit that
      const vec3f halfSize(2.5f,3.5f,1.5f);
      const float tx = halfSize.x / std::max(fabsf(dir.x),1e-6f);
      const float ty = halfSize.y / std::max(fabsf(dir.y),1e-6f);
      const float tz = halfSize.z / std::max(fabsf(dir.z),1e-6f);
      const float t  = std::min(tx,std::min(ty,tz));
      const vec3f P  = t * dir;

      if (t == tz) {
        if (dir.z < 0.f) return floor;
        // ceiling: five long strips from front to back
        const float distToStrip = fabsf(P.x - .9f*roundf(P.x/.9f));
        return (distToStrip < .055f && fabsf(P.y) < 3.f) ? strip : wall;
      }
      // walls: two horizontal strips, which end before the corners
      const float along = (t == tx) ? P.y : P.x;
      const float width = (t == tx) ? halfSize.y : halfSize.x;
      const bool  onStrip
        =  fabsf(along) < width-.4f
        && (fabsf(P.z-.85f) < .04f || fabsf(P.z-.1f) < .04f);
      return onStrip ? strip : wall;
    }
    
    /*! same for the 'full' light cage: a cube with a grid of light
        strips on each of its sides */
    static float fullLightCageRadiance(vec3f dir)
    {
      const float strip = 60.f, wall = .25f;
      // number of strips in each direction, and their (half) width
      const int   numStrips = 4;
      const float halfWidth = .014f;

      const vec3f a(fabsf(dir.x),fabsf(dir.y),fabsf(dir.z));
      const float maxDim = std::max(a.x,std::max(a.y,a.z));
      // position on that side of the cube, in [-1,+1]
      const vec3f P = dir / maxDim;
      const vec2f uv
        = maxDim == a.x ? vec2f(P.y,P.z)
        : maxDim == a.y ? vec2f(P.x,P.z)
        :                 vec2f(P.x,P.y);
      auto onStrip = [&](float f) {
        // strips are centered in cells, so none are on the cube's edges
        const float cell = (f+1.f)*.5f*numStrips;
        return fabsf(cell-floorf(cell)-.5f)*2.f/numStrips < halfWidth;
      };
      return onStrip(uv.x) || onStrip(uv.y) ? strip : wall;
    }
    
    mini::EnvMapLight::SP createLightCage(float intensity, vec3f up,
                                          bool full)
    {
      const vec2i size(2048,1024);
      const int   samplesPerAxis = 3;
      const float pi = (float)M_PI;

      mini::Texture::SP texture = mini::Texture::create();
      texture->size   = size;
      texture->format = mini::Texture::FLOAT4;
      texture->data.resize(size.x*(size_t)size.y*sizeof(vec4f));
      vec4f *texels = (vec4f *)texture->data.data();

      double sum = 0., sumWeights = 0.;
      for (int iy=0;iy<size.y;iy++) {
        const float weight = sinf((iy+.5f)/size.y*pi);
        for (int ix=0;ix<size.x;ix++) {
          float radiance = 0.f;
          for (int sy=0;sy<samplesPerAxis;sy++)
            for (int sx=0;sx<samplesPerAxis;sx++) {
              const float phi
                = (ix+(sx+.5f)/samplesPerAxis)/size.x * 2.f*pi;
              const float theta
                = (iy+(sy+.5f)/samplesPerAxis)/size.y * pi;
              // first row is straight down
              const vec3f dir(cosf(phi)*sinf(theta),
                              sinf(phi)*sinf(theta),
                              -cosf(theta));
              radiance += full
                ? fullLightCageRadiance(dir)
                : lightCageRadiance(dir);
            }
          radiance /= samplesPerAxis*samplesPerAxis;
          texels[ix+iy*(size_t)size.x] = vec4f(vec3f(radiance),1.f);
          sum        += weight*radiance;
          sumWeights += weight;
        }
      }
      const float scale = float(intensity * sumWeights / sum);
      for (size_t i=0;i<size.x*(size_t)size.y;i++)
        texels[i] = vec4f(scale*texels[i].x,scale*texels[i].y,
                          scale*texels[i].z,1.f);

      mini::EnvMapLight::SP light = mini::EnvMapLight::create();
      light->texture = texture;
      up = normalize(up);
      const vec3f other
        = fabsf(up.x) < .9f ? vec3f(1.f,0.f,0.f) : vec3f(0.f,1.f,0.f);
      light->transform.l.vz = up;
      light->transform.l.vy = normalize(cross(up,other));
      light->transform.l.vx = cross(light->transform.l.vy,up);
      light->transform.p    = vec3f(0.f);
      return light;
    }
    
  }
}
