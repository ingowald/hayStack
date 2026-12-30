// SPDX-FileCopyrightText: Copyright (c) 2026++ Ingo Wald
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include "hayStack/common.h"
#include "miniScene/Scene.h"

namespace hs {
  namespace loader {

    /*! creates an environment map that looks like the 'light cages' used
        for judging the shape of cars: a darker room with long, bright
        light strips on ceiling and walls, which show up as easily
        recognizable reflections on anything glossy.

        If 'full' is set, all six sides of the room (including the
        floor) have the same grid of light strips instead; that is for
        objects that do not stand on any ground.

        An intensity of 1 is about as much light as from an ambient
        light with radiance 1. */
    mini::EnvMapLight::SP createLightCage(float intensity, vec3f up,
                                         bool full);
    
  }
}
