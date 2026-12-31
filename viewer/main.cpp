// SPDX-FileCopyrightText: Copyright (c) 2023++ Ingo Wald
// SPDX-License-Identifier: Apache-2.0

#include "viewer/render/HayMaker.h"
#include "hayStack/loader/DataLoader.h"
#include "hayStack/loader/XFContent.h"
#if HS_SERVER || HS_CLIENT
# include "viewer/ClientServer.h"
#endif
#if HS_VIEWER || HS_CLIENT
# include "viewer/Viewer.h"
#else
# define STB_IMAGE_WRITE_IMPLEMENTATION 1
# define STB_IMAGE_IMPLEMENTATION 1
#endif
#include "stb/stb_image.h"
#include "stb/stb_image_write.h"
#if HS_CUDA
# include <cuda_runtime_api.h>
#endif

namespace hm {

  double t_last_render;
  
  typedef enum { DPMODE_NOT_SPECIFIED,
                 DPMODE_DATA_PARALLEL,
                 DPMODE_DATA_REPLICATED } DPMode;

  struct FromCL {
    /*! data groups per rank. '0' means 'auto - use few as we can, as
      many as we have to fit for given number of ranks */
    int dpr = 0;
    /*! num data groups. '0' will become '1' by default, but allows us
        for specifying 'hasn't been specified', which in turn allows
        the mpi mode to set it to either '1' or '1 per rank' depending
        on choesn dpmode */
    int ndg = 0;

    struct {
      int port = 8628;
      std::string server = "localhost";
    } remote;
    int maxVolumeBounces = 1;
    
    bool forceSingleGPU = false;
    /*! use gpuIDs={-1} instead of calling selectGPUs() */
    bool testMultiGPU = false;
    
    DPMode dpMode = DPMODE_NOT_SPECIFIED;
    /*! whether '-dp' was given explicitly; dpMode alone can't tell us
        because '-ndg' sets that, too */
    bool dpFlagGiven = false;
    
    /*! which color map to use for color mapping (if applicable) */
    int cmID = 0;
    
    bool mergeUnstructuredMeshes = false;
    vec4f bgColor { NAN, NAN, NAN, NAN };
    float ambientRadiance = .6f;
    std::string xfFileName = "";
    std::string outFileName = "hayStack.png";
    vec2i fbSize = { 800,600 };
    int  numExtraDisplayRanks = 0;
    int  numFramesAccum = 1;
    int  spp            = 1;
    bool verbose = true;
    //    CmdLineCamera camera;
    hs::Camera camera;
    bool denoise = true;
    std::vector<hs::Camera> cameraPath;
    // struct {
    //   vec3f vp0, vp1;
    //   vec3f vi0, vi1;
    //   int numSteps = 0;
    // } cameraPath;
    bool measure = 0;
    int measure_numFrames = 0;
    std::string envMapFileName;
    hs::VolumeScatterSettings scatterSettings;
  };
  FromCL fromCL;
  
  // std::string FromCL::outFileName = "hayStack.png";
  // bool FromCL::measure = 0;
  // bool FromCL::verbose = true;

  inline bool verbose() { return fromCL.verbose; }
  
  void usage(const std::string &error="")
  {
    std::cout << "./hs{Offline,Viewer,ViewerQT} ... <args>" << std::endl;
    std::cout << "w/ args:" << std::endl;
    std::cout << "-xf file.xf   ; specify transfer function" << std::endl;
    if (!error.empty())
      throw std::runtime_error("fatal error: " +error);
    exit(0);
  }

  inline mini::common::vec3f get3f(char **av, int &i)
  {
    float x = std::stof(av[++i]);
    float y = std::stof(av[++i]);
    float z = std::stof(av[++i]);
    return mini::common::vec3f(x,y,z);
  }

  size_t computeHashFromString(const char *s)
  {
    size_t hash = 0;
    size_t FNV_PRIME = 0x00000100000001b3ull;
    for (int i=0;s[i] != 0;i++)
      hash = hash * FNV_PRIME ^ s[i];
    return hash;
  }
  
  std::vector<int> parseCommaSeparatedListOfInts(std::string s)
  {
    std::vector<std::string> tokens;
    int last = 0;
    while (true) {
      int pos = s.find(",");
      if (pos == s.npos) {
        tokens.push_back(s);
        break;
      } else {
        tokens.push_back(s.substr(0,pos));
        s = s.substr(pos+1);
      }
    }
    
    std::vector<int> result;
    for (auto s : tokens)
      if (s != "")
        result.push_back(std::stoi(s));
    return result;
  }

#if HS_MPI
  void determineLocalProcessID(hs::Comm::SP world, int &localRank, int &localSize)
  {
    world->barrier();
    std::vector<char> hostName(10000);
    gethostname(hostName.data(),hostName.size());
    size_t hash = computeHashFromString(hostName.data());
    std::vector<size_t> allHostHashes(world->size);
    world->allGather(hash,allHostHashes);
    // MPI_Allgather(&hash,sizeof(hash),MPI_BYTE,
    //               allHostHashes.data(),sizeof(hash),MPI_BYTE,
    //               world->comm);
    localRank = 0;
    localSize = 0;
    for (int i=0;i<world->size;i++) {
      if (allHostHashes[i] != hash) continue;
      localSize++;
      if (i < world->rank) localRank++;
    }

    for (int i=0;i<world->size;i++) {
      world->barrier();
      if (i != world->rank) continue;
      std::cout << "#hs(" << world->rank << "): determined local rank/size as "
                << localRank << "/" << localSize << std::endl;
    }
  }
#endif

  int getIntFromEnv(const char *varName, int fallback)
  {
    const char *var = getenv(varName);
    if (!var) return fallback;
    return std::stoi(var);
  }

  /*! number of GPUs that cuda can see (this respects
      CUDA_VISIBLE_DEVICES); 0 if there are none, or if haystack was
      built without cuda */
  int getNumCudaDevices()
  {
#if HS_CUDA
    int count = 0;
    if (cudaGetDeviceCount(&count) != cudaSuccess) return 0;
    return count;
#else
    return 0;
#endif
  }

  /*! which of the processes on this node we are, as told by whatever
      launched us; or -1 if unknown (e.g., if not launched through
      mpirun). Other than determineLocalProcessID() this also works
      before MPI is initialized */
  int getLocalRankFromLauncher()
  {
    for (auto varName : { "OMPI_COMM_WORLD_LOCAL_RANK", // open mpi
                          "MPI_LOCALRANKID",            // mpich, intel mpi
                          "MV2_COMM_WORLD_LOCAL_RANK",  // mvapich
                          "SLURM_LOCALID" }) {
      const char *var = getenv(varName);
      if (var && *var) return atoi(var);
    }
    return -1;
  }

  /*! make sure that this rank's GPU has an active cuda context, which
      has to happen _before_ MPI gets initialized: open mpi only
      enables direct GPU-to-GPU transfers between ranks on the same
      node if there already is one at that time, and otherwise silently
      copies everything through host memory, which is several times
      slower. The GPU chosen here should be the (first) one that
      selectGPUs() will later pick. */
  void activateGPUBeforeMPI()
  {
#if HS_CUDA
    const int localRank = getLocalRankFromLauncher();
    const int numDevices = getNumCudaDevices();
    if (localRank < 0 || numDevices == 0) return;

    int gpuID = localRank;
    const char *hcd = getenv("HS_CUDA_DEVICES");
    const char *cvd = getenv("CUDA_VISIBLE_DEVICES");
    if (hcd && *hcd)
      gpuID = atoi(hcd);
    else if (cvd && *cvd)
      gpuID = 0;
    if (gpuID < 0) gpuID = 0;

    // setting the device alone does not create a context in older
    // versions of cuda, but allocating memory always does
    void *mem = nullptr;
    if (cudaSetDevice(gpuID % numDevices) == cudaSuccess &&
        cudaMalloc(&mem,1) == cudaSuccess)
      cudaFree(mem);
    else
      std::cerr << "#hs: could not activate GPU before initializing MPI;"
                << " MPI may be slow" << std::endl;
#endif
  }

  std::vector<int> selectGPUs(Comm::SP world, int localRank, int localSize)
  {
#ifdef __APPLE__
    return { -1 };
#endif
    std::cout << "#hs(" << world->rank << ":" << localRank << "/" << localSize << "): selecting GPUs ... " << std::endl;
    const char *hcd = getenv("HS_CUDA_DEVICES");
    if (hcd) {
      std::cout << "#hs(" << world->rank << "): found HS_CUDA_DEVICES, using this" << std::endl;
      return parseCommaSeparatedListOfInts(hcd);
    }

    if (world->size == 1
        && fromCL.dpFlagGiven
        && fromCL.dpMode == DPMODE_DATA_PARALLEL
        && !fromCL.forceSingleGPU) {
      // single process, and user asked for data parallel: use all GPUs
      // cuda can see. if that isn't enough to give each data group its
      // own GPU we'd silently drop some groups, so don't do it then.
      int numDevices = getNumCudaDevices();
      if (numDevices > 0 && numDevices >= fromCL.ndg) {
        std::cout << "#hs: single-process data parallel mode, using all "
                  << numDevices << " GPU(s) reported by cuda" << std::endl;
        std::vector<int> result;
        for (int i=0;i<numDevices;i++)
          result.push_back(i);
        return result;
      }
    }
    
    const char *cvd = getenv("CUDA_VISIBLE_DEVICES");
    if (cvd && *cvd) {
      std::cout << "#hs(" << world->rank << "): found CUDA_VISIBLE_DEVICES being set in env, using GPUs 0,1,... etc" << std::endl;
      // only need to know how many there are, cuda re-numbers them to
      // 0,1,...; do not parse as ints, entries can also be UUIDs
      int numGPUs = 1;
      for (const char *c = cvd; *c; ++c)
        if (*c == ',') numGPUs++;
      std::vector<int> result;
      for (int i=0;i<numGPUs;i++)
        result.push_back(i);
      return result;
    }

    if (world->size > 1)
      // we're in MPI mode. let's assume the user wants one gpu per
      // rank, and that if he launched multiple ranks on the same node
      // he wants a different one on each rank.
      return { localRank % localSize };

    /* iw - might possibhly want to allow a user to specify - command
       line ? - that there's N different GPus to use. for now, other
       than for '-dp' (see above) assume user will set this via
       HS_CUDA_DEVICES if requried. */
    
    // from here on we're single-rank, but might still have multiple GPUs.
    if (fromCL.ndg > 1) {
      std::cout << "#hs: we're running single-process, but user specified multiple data groups; creating one gpu ID for each" << std::endl;
      std::vector<int> result;
      for (int i=0;i<fromCL.ndg;i++)
        result.push_back(i);
      return result;
    }
    
    std::cout << "#hs: running in non-mpi, non-data parallel mode.single data rank per process, no dedicated gpus specified in env -> selecting gpuIDs={-1} to indicate 'any you can'" << std::endl;
    return { -1 };
  }
    
  inline float lerp_l(float f, float a, float b)
  { return (1.f-f)*a + f*b; }
  inline mini::common::vec3f lerp_l(float f,
                                    mini::common::vec3f a,
                                    mini::common::vec3f b)
  { return (1.f-f)*a + f*b; }
  
  // void addCameraPath(int numSteps,
  //                    CmdLineCamera c0,
  //                    CmdLineCamera c1)
  // {
  //   for (int i=0;i<numSteps;i++) {
  //     float f = i/(numSteps-1.f);
  //     CmdLineCamera c;
  //     c.vp = lerp_l(f,c0.vp,c1.vp);
  //     c.vi = lerp_l(f,c0.vi,c1.vi);
  //     c.vu = lerp_l(f,c0.vu,c1.vu);
  //     c.fovy = lerp_l(f,c0.fovy,c1.fovy);
  //     fromCL.cameraPath.push_back(c);
  //   }
  // }

  void addCamerasFromFile(const std::string &fileName)
  {
    std::ifstream in(fileName.c_str());
    if (!in)
      throw std::runtime_error("could not open cameras from '"+fileName+"'");
    std::string line;
    while (in.good()) {
      std::getline(in,line);
      hs::Camera c = fromCL.camera;
      int rc = sscanf(line.c_str(),"--camera %f %f %f %f %f %f %f %f %f -fovy %f",
                      &c.vp.x,
                      &c.vp.y,
                      &c.vp.z,
                      &c.vi.x,
                      &c.vi.y,
                      &c.vi.z,
                      &c.vu.x,
                      &c.vu.y,
                      &c.vu.z,
                      &c.perspective.fovy);
      if (rc != 10)
        break;
      fromCL.cameraPath.push_back(c);
    }
  }

  /*! passes all given transfer functions (those that rank 0 has
      loaded via xf:// content, including the one from -xf) on to the
      renderer. Must only be called on rank 0, since that's the only
      rank that has them. Any xfName that is used by a volume but
      that doesn't have a transfer function in 'xfs' gets a newly
      created (default) one added to 'xfs', using the scatter
      settings from the command line. */
  void applyAllTransferFunctions(RenderEngineInterface *renderer,
                                 std::map<std::string,
                                 VolumeTransferFunctionSet::SP> &xfs)
  {

    // make sure every xf name used anywhere has a transfer function
    for (auto &it : renderer->gatherXFNames()) {
      const std::string &xfName = it.first;
      if (xfs.find(xfName) != xfs.end())
        continue;
      std::cout << "#hs: no transfer function loaded for '" << xfName
                << "', creating default one" << std::endl;
      auto xf = std::make_shared<VolumeTransferFunctionSet>();
      xf->scatterSettings = fromCL.scatterSettings;
      xfs[xfName] = xf;
    }
    
    if (xfs.empty()) return;
    for (auto &it : xfs) {
      std::cout << "#hs: applying transfer function '" << it.first << "'" << std::endl;
      renderer->setTransferFunctionSet(it.first,*it.second);
    }
    renderer->resetAccumulation();
  }
  
}

using namespace hm;

int main(int ac, char **av)
{
#if HS_MPI
  activateGPUBeforeMPI();
#endif
  hs::Comm::mpiInit(ac, av);
  
  /*! create MPI world, or wrapper equivalent */
  hs::Comm::SP world = hs::Comm::createMPIWorld();
  
  world->barrier();
  if (world->rank == 0) {
    std::cout << "#hv: hsviewer starting up" << std::endl; fflush(0);
  }
  world->barrier();

  hs::loader::DynamicDataLoader loader(world);
  /*! the partition(s) this rank will load, plus the data all ranks
      share; gets filled in by the cmdline parsing and the loader */
  LocalPartitions *localPartitions = new LocalPartitions;
  for (int i=1;i<ac;i++) {
    const std::string arg = av[i];
    if (arg[0] != '-') {
      loader.addContent(arg);
    } else if (arg == "--no-bg") {
      fromCL.bgColor = ::mini::common::vec4f(0.f);
    } else if (arg == "--connect") {
      fromCL.remote.server = av[++i];
      fromCL.remote.port = std::stoi(av[++i]);
    } else if (arg == "--denoise" || arg == "-denoise") {
      fromCL.denoise = true;
    } else if (arg == "--no-denoise" || arg == "-no-denoise"
               || arg == "--no-denoising"  || arg == "-no-denoising") {
      fromCL.denoise = false;
    } else if (arg == "--bg-color") {
      fromCL.bgColor.x = std::stof(av[++i]);
      fromCL.bgColor.y = std::stof(av[++i]);
      fromCL.bgColor.z = std::stof(av[++i]);
      fromCL.bgColor.w = std::stof(av[++i]);
    } else if (arg == "-dp" || arg == "--data-parallel") {
      fromCL.dpFlagGiven = true;
      fromCL.dpMode = DPMODE_DATA_PARALLEL;
    } else if (arg == "--test-multiGPU") {
      fromCL.testMultiGPU = true;
    } else if (arg == "-sg" || arg == "--single-gpu") {
      fromCL.forceSingleGPU = true;
    } else if (arg == "-dp1" || arg == "-dpsg" || arg == "--data-parallel-single-gpu") {
      fromCL.dpMode = DPMODE_DATA_PARALLEL;
      fromCL.forceSingleGPU = true;
    } else if (arg == "-dr" || arg == "--data-replicated") {
      fromCL.dpMode = DPMODE_DATA_REPLICATED;
    } else if (arg == "-cm" || arg == "--color-map") {
      fromCL.cmID = std::stoi(av[++i]);
    } else if (arg == "-env" || arg == "--env-map") {
      fromCL.envMapFileName = av[++i];
      localPartitions->replicated.sharedLights.envMap = fromCL.envMapFileName;
    } else if (arg == "--light-cage" || arg == "--light-cage-full") {
      localPartitions->replicated.sharedLights.lightCage = std::stof(av[++i]);
      localPartitions->replicated.sharedLights.lightCageIsFull
        = (arg == "--light-cage-full");
    } else if (arg == "--num-frames") {
      fromCL.numFramesAccum = std::stoi(av[++i]);
    } else if (arg == "--ambient") {
      fromCL.ambientRadiance = std::stof(av[++i]);
    } else if (arg == "-spp" || arg == "-ppp" || arg == "--paths-per-pixel") {
      fromCL.spp = std::stoi(av[++i]);
    } else if (arg == "--no-multi-scatter") {
      fromCL.scatterSettings.enabled = false;
    } else if (arg == "--max-volume-bounces") {
      fromCL.scatterSettings.maxVolumeBounces = std::stoi(av[++i]);
    } else if (arg == "--anisotropy") {
      fromCL.scatterSettings.medium.anisotropy = std::stof(av[++i]);
    } else if (arg == "--emission-strength") {
      fromCL.scatterSettings.medium.emissionStrength = std::stof(av[++i]);
    } else if (arg == "-mum" || arg == "--merge-unstructured-meshes" || arg == "--merge-umeshes") {
      fromCL.mergeUnstructuredMeshes = true;
    } else if (arg == "--no-mum") {
      fromCL.mergeUnstructuredMeshes = false;
    } else if (arg == "--default-radius") {
      loader.defaultRadius = std::stof(av[++i]);
    } else if (arg == "--measure") {
      fromCL.measure = true;
    } else if (arg == "--measure-frames") {
      fromCL.measure = true;
      fromCL.measure_numFrames = std::stoi(av[++i]);
    } else if (arg == "-o") {
      fromCL.outFileName = av[++i];
    } else if (arg == "--dir-light") {
      mini::DirLight light;
      light.direction = get3f(av,i);
      light.radiance  = get3f(av,i);
      localPartitions->replicated.sharedLights.directional.push_back(light);
    } else if (arg == "--quad-light") {
      mini::QuadLight light;
      light.corner   = get3f(av,i);
      light.edge0    = get3f(av,i);
      light.edge1    = get3f(av,i);
      light.emission = get3f(av,i);
      localPartitions->replicated.sharedLights.quad.push_back(light);
    } else if (arg == "--quad-light-centered") {
      mini::QuadLight light;
      vec3f center   = get3f(av,i);
      light.edge0    = get3f(av,i);
      light.edge1    = get3f(av,i);
      light.corner   = center - 0.5f*(light.edge0+light.edge1);
      light.emission = get3f(av,i);
      localPartitions->replicated.sharedLights.quad.push_back(light);
    } else if (arg == "--lights") {
      std::string lightsFileName = av[++i];
      std::cout << "#hs: importing lights from " << lightsFileName << std::endl;
      mini::Scene::SP lightsScene = mini::Scene::load(lightsFileName);
      for (auto light : lightsScene->quadLights)
        localPartitions->replicated.sharedLights.quad.push_back(light);
      for (auto light : lightsScene->dirLights)
        localPartitions->replicated.sharedLights.directional.push_back(light);
        
    } else if (arg == "--camera-pdu") {
      fromCL.camera.vp = get3f(av,i);
      fromCL.camera.vi = fromCL.camera.vp + get3f(av,i);
      fromCL.camera.vu = get3f(av,i);
    } else if (arg == "--camera-near-clip") {
      fromCL.camera.nearClip = std::stof(av[++i]);
    } else if (arg == "--camera") {
      fromCL.camera.vp = get3f(av,i);
      fromCL.camera.vi = get3f(av,i);
      fromCL.camera.vu = get3f(av,i);
    } else if (arg == "--cameras-from-file") {
      hm::addCamerasFromFile(av[++i]);
    } else if (arg == "-fovy") {
      fromCL.camera.perspective.fovy = std::stof(av[++i]);
      fromCL.camera.type = hs::Camera::PERSPECTIVE;
    } else if (arg == "-ortho" || arg == "--ortho") {
      fromCL.camera.ortho.height = std::stof(av[++i]);
      fromCL.camera.type = hs::Camera::ORTHO;
    } else if (arg == "-xf") {
      fromCL.xfFileName = av[++i];
    } else if (arg == "-res" || arg == "-os" || arg == "--output-size") {
      fromCL.fbSize.x = std::stoi(av[++i]);
      fromCL.fbSize.y = std::stoi(av[++i]);
    } else if (arg == "-ndg") {
      fromCL.ndg = std::stoi(av[++i]);
      fromCL.dpMode
        = (fromCL.ndg == 1)
        ? DPMODE_DATA_REPLICATED
        : DPMODE_DATA_PARALLEL;
    } else if (arg == "-dpr") {
      fromCL.dpr = std::stoi(av[++i]);
    } else if (arg == "-h" || arg == "--help") {
      usage();
    } else {
      usage("unknown cmd-line argument '"+arg+"'");
    }    
  }

  if (!fromCL.xfFileName.empty())
    // transfer function specified on cmdline - load this as
    // replicated content (under default name, "xf0")
    hs::loader::XFContent::create
      (&loader,hs::loader::ResourceSpecifier("xf://"+fromCL.xfFileName));

  // hs::VolumeTransferFunctionSet cliVolumeXfs;
  // bool haveCliVolumeXfs = false;
  // if (!fromCL.xfFileName.empty()) {
  //   cliVolumeXfs = hs::VolumeTransferFunctionSet::load(fromCL.xfFileName);
  //   haveCliVolumeXfs = true;
  //   fromCL.scatterSettings = cliVolumeXfs.scatterSettings;
  // }

  int localRank = 0, localSize = 1;
#if HS_MPI
  determineLocalProcessID(world,localRank,localSize);
#endif
  world->barrier();
  std::vector<int> gpuIDs;
  for (int i=0;i<world->size;i++) {
    world->barrier();
    if (i != world->rank) continue;
    if (fromCL.testMultiGPU)
      gpuIDs = { -1 };
    else
      gpuIDs = selectGPUs(world,localRank,localSize);
  }
  assert(!gpuIDs.empty());

  // Don't let one rank enter MPI_Finalize while others start loading data.
  const int missingMode = (fromCL.dpMode == DPMODE_NOT_SPECIFIED);
  if (world->size > 1 && world->allReduceMax(missingMode)) {
    if (world->rank == 0)
      std::cerr << "#hs: missing MPI data mode. Specify -dp (--data-parallel), "
                   "-dr (--data-replicated), or -ndg <n> on every rank.\n";
    Comm::mpiFinalize();
    exit(world->rank == 0 ? 1 : 0);
  }

  PING; PRINT(gpuIDs.size());

  if (fromCL.ndg == 0) {
    if (fromCL.dpMode == DPMODE_DATA_PARALLEL && world->size > 1)
      // we _are_ run in mpi mode with more than one rank, and in data
      // _parallel_mode. if not otherwise specified, use one data
      // group per rank))
      fromCL.ndg = world->size;
    else if (fromCL.dpMode == DPMODE_DATA_PARALLEL && !fromCL.forceSingleGPU)
      // single process, but data parallel: one data group per GPU
      fromCL.ndg = (int)gpuIDs.size();
    else
      fromCL.ndg = 1;
  } else if (world->size > 1) {
    if (fromCL.ndg > world->size)
      // note we can still have islands if we run multiple ranks per node (w/ one gpu per rank)
      throw std::runtime_error("hs.mpi: cannot have more data groups than ranks!?");
    if (world->size % fromCL.ndg)
      throw std::runtime_error("hs.mpi: world size is not a multipel of num data groups. can't form cycles this way");
  } 
  
  int numDataGroupsGlobally = fromCL.ndg;
  int dataPerRank   = fromCL.dpr;
  //  LocalModel thisRankData;
  localPartitions->replicated.sharedLights.lightCageUp = fromCL.camera.vu;
  loader.loadData(*localPartitions,numDataGroupsGlobally,dataPerRank);
  if (fromCL.mergeUnstructuredMeshes) {
    std::cout << "merging potentially separate unstructured "
              << "meshes into single mesh" << std::endl;
    localPartitions->mergeUnstructuredMeshes();
    std::cout << "done mergine umeshes..." << std::endl;
  }
  
  int numPartitionsLocally = localPartitions->numPartitionsOnThisRank();
  if (numPartitionsLocally == 0)
    throw std::runtime_error("no partitions on this rank!?");
  world->barrier();

  // std::vector<int> gpuIDs;
  std::vector<DeviceConfig> deviceConfigs;
  for (int i=0;i<gpuIDs.size();i++) {
    DeviceConfig dc;
    dc.gpuID = gpuIDs[i];
    dc.localPartitionIndex = i % numPartitionsLocally;
    deviceConfigs.push_back(dc);
  }

  GlobalRenderSettings &globalRenderSettings
    = localPartitions->replicated.globalRenderSettings;
  globalRenderSettings.enablePrincipledVolumes = fromCL.scatterSettings.enabled;
  globalRenderSettings.samplesPerPixel = fromCL.spp;
  globalRenderSettings.ambientRadiance = fromCL.ambientRadiance;
  globalRenderSettings.bgColor = fromCL.bgColor;
  globalRenderSettings.defaultColorMapIndex = fromCL.cmID;
  globalRenderSettings.denoise = fromCL.denoise;
  
  RenderEngineInterface *renderer = nullptr;

  // remember which transfer functions were actually loaded from
  // file, before applyAllTransferFunctions() adds defaults for the
  // rest; the viewer uses these to initialize its editor. names used
  // by volumes but without a loaded xf get added once the renderer
  // exists, below
  std::map<std::string,VolumeTransferFunctionSet::SP> loadedXFs
    = localPartitions->rank0.transferFunctions;

#if HS_CLIENT
  HSClient remote(fromCL.remote.server,fromCL.remote.port);
  renderer = &remote;
#else
  HayMaker *hayMaker
    = new HayMaker(// mpi/peers:
                   world,
                   // the parition(s) we have loaded locally on this rank
                   localPartitions,
                   deviceConfigs);

  /* build the initial anari world on *every* rank, before workers
     go into MPIRenderEngine::runWorker() - the workers only ever do
     what the viewer rank tells them to, and there is no command for
     this, so if only rank 0 did it the workers' worlds would stay
     empty */
  if (world->rank == 0)
    std::cout << MINI_TERMINAL_CYAN
              << "#hs: building data groups"
              << MINI_TERMINAL_DEFAULT << std::endl;
  hayMaker->renderInitialAnariWorld();

  world->barrier();
  if (world->size == 1)
    // no MPI, render directly
    renderer = hayMaker;
  else if (world->rank == 0) {
    // we're in MPI mode, _and_ the rank that runs the viewer
    renderer = new MPIRenderEngine(world,hayMaker);
  } else {
    // we're in MPI mode, but one of the passive workers (ie NOT running the viewer)
    MPIRenderEngine::runWorker(world,hayMaker);
    world->barrier(); /*! <-- will match the one after viewer or
                          offline terminates */
    Comm::mpiFinalize();
    
    exit(0);
  }



  // hayMaker->setVolumeScatterSettings(fromCL.scatterSettings);
  // hayMaker->setEmissionTransferFunction(
  //   haveCliVolumeXfs ? crliVolumeXfs.emission : hs::TransferFunction{});

  // if (!fromCL.xfFileName.empty()) {
  //   hayMaker->setTransferFunction(cliVolumeXfs.opacity);
  // }
  // if (!fromCL.xfFileName.empty()) {
  //   auto xf = hs::VolumeTransferFunctionSet::load(fromCL.xfFileName);
  //   renderer->setTransferFunctionSet(xf);
  //   renderer->resetAccumulation();
  // }


  // world->barrier();
  if (world->rank == 0)
    std::cout << MINI_TERMINAL_CYAN
              << "#hs: creating context"
              << MINI_TERMINAL_DEFAULT << std::endl;
  // world->barrier();

# endif

  const std::vector<std::pair<std::string,range1f>> allUsedXfNames
    = renderer->gatherXFNames();
  for (auto &it : allUsedXfNames) {
    const std::string &xfName = it.first;
    if (loadedXFs.find(xfName) != loadedXFs.end())
      continue;
    auto xf = std::make_shared<VolumeTransferFunctionSet>(it.second);
    xf->scatterSettings = fromCL.scatterSettings;
    loadedXFs[xfName] = xf;
  }



  applyAllTransferFunctions(renderer,loadedXFs);



  const BoundsData worldBounds = renderer->getWorldBounds();
  bool modelHasVolumeData = !worldBounds.scalars.empty();

  if (world->rank == 0)
    std::cout << MINI_TERMINAL_CYAN
              << "#hs: world bounds is " << worldBounds
              << MINI_TERMINAL_DEFAULT << std::endl;

  if (fromCL.camera.vp == fromCL.camera.vi) {
    fromCL.camera.vp
      = worldBounds.spatial.center()
      + mini::common::vec3f(-.3f, .7f, +1.f) * worldBounds.spatial.span();
    fromCL.camera.vi = worldBounds.spatial.center();
  }

  
#if HS_SERVER
  // in 'server' mode, we just open a socket, wait for viewer to
  // connect, and then 'forward' all viewer-specific commands as if we
  // were a local viewer
  HSServer hsServer__create_waitForClient_and_run(renderer);
#elif HS_VIEWER || HS_CLIENT
  Viewer viewer(worldBounds,
                fromCL.scatterSettings,
                renderer,//&world,
                fromCL.camera,
                loadedXFs);

  // viewer.show();
  viewer.enableFlyMode();
  viewer.enableInspectMode();
  viewer.setWorldScale(length(worldBounds.spatial.span()));
  viewer.setCameraOrientation
    (/*origin   */fromCL.camera.vp,
     /*lookat   */fromCL.camera.vi,
     /*up-vector*/fromCL.camera.vu,
/*fovy(deg)*//*ignore now ,we handle that differently*/fromCL.camera.perspective.fovy);

  // if (!fromCL.xfFileName.empty())
  //   viewer.loadXF(fromCL.xfFileName);

  viewer.showAndRun();
#else

  auto &fbSize = fromCL.fbSize;
  std::vector<uint32_t> pixels(fbSize.x*fbSize.y);
  std::vector<float> depth(fbSize.x*fbSize.y);
  renderer->resize((const mini::common::vec2i&)fbSize,pixels.data(),
                   /*hasDepth*/true,
                   depth.data());
  hs::Camera camera = fromCL.camera;;
  renderer->setCamera(camera);
  
  if (!fromCL.cameraPath.empty()) {
    std::cout << "rendering camera path sequence" << std::endl;
    for (int frameID=0;frameID<fromCL.cameraPath.size();frameID++) {
      // hs::Camera camera;
      auto camera = fromCL.cameraPath[frameID];
      // camera.vi = c.vi;
      // camera.vp = c.vp;
      // camera.vu = c.vu;
      // camera.fovy = c.fovy;
      renderer->setCamera(camera);
      renderer->renderFrame();
      stbi_flip_vertically_on_write(true);
      char suffix[100];
      sprintf(suffix,"_frame%05i.png",frameID);
      std::string fileName = fromCL.outFileName+std::string(suffix);
      std::cout << " ... saving frame " << fileName << std::endl;
      stbi_write_png(fileName.c_str(),fbSize.x,fbSize.y,4,
                     pixels.data(),fbSize.x*sizeof(uint32_t));
    }
    renderer->terminate();
    world->barrier();
    Comm::mpiFinalize();
    exit(0);
  }
  
  if (fromCL.measure) {
    int numFramesRendered = 0;
    const int measure_warmup_frames = 2;
    const int measure_max_frames = 100;
    const float measure_max_seconds = 60.f;
    double measure_t0 = 0.;

    while (true) {
      if (numFramesRendered == measure_warmup_frames)
        measure_t0 = getCurrentTime();
      
      double t0 = getCurrentTime();
      renderer->renderFrame();
      ++numFramesRendered;
      double t1 = getCurrentTime();

      bool measureFixedSPP = fromCL.measure_numFrames > 0;
      int numFramesMeasured = numFramesRendered - measure_warmup_frames;
      float numSecondsMeasured
        = (numFramesMeasured < 1)
        ? 0.f
        : float(t1 - measure_t0);

      bool doneMeasuring
        = measureFixedSPP
        ? (numFramesMeasured == fromCL.measure_numFrames)
        : (numFramesMeasured >= measure_max_frames ||
           numSecondsMeasured >= measure_max_seconds);
      if (doneMeasuring) {
        std::cout << "measure: rendered " << numFramesMeasured << " frames in " << numSecondsMeasured << ", that is:" << std::endl;
        std::cout << "FPS " << double(numFramesMeasured/numSecondsMeasured) << std::endl;
        stbi_flip_vertically_on_write(true);
        std::cout << "saving in " << fromCL.outFileName.c_str() << std::endl;
        stbi_write_png(fromCL.outFileName.c_str(),fbSize.x,fbSize.y,4,
                       pixels.data(),fbSize.x*sizeof(uint32_t));
        
        renderer->terminate();
        world->barrier();
        Comm::mpiFinalize();
        exit(0);
      }
    }
  }
  for (int i=0;i<fromCL.numFramesAccum;i++) {
    renderer->renderFrame();
  }

  stbi_flip_vertically_on_write(true);
  std::cout << "saving in " << fromCL.outFileName.c_str() << std::endl;
  stbi_write_png(fromCL.outFileName.c_str(),fbSize.x,fbSize.y,4,
                 pixels.data(),fbSize.x*sizeof(uint32_t));

#endif
  renderer->terminate();
  world->barrier();
  Comm::mpiFinalize();

  return 0;
}
