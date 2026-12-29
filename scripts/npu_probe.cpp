// Standalone lab probe. Never opens the camera or changes the active model.
#include <rknn_api.h>
#include <opencv2/imgcodecs.hpp>
#include <opencv2/imgproc.hpp>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <vector>

namespace fs = std::filesystem;
using Clock = std::chrono::steady_clock;
static void check(int rc, const char* stage) {
  if (rc != RKNN_SUCC) throw std::runtime_error(std::string(stage) + " rc=" + std::to_string(rc));
}
struct Context {
  rknn_context value{};
  ~Context() { if (value) rknn_destroy(value); }
};

int main(int argc, char** argv) try {
  if (argc != 4) throw std::runtime_error("probe MODEL IMAGE NEW_DIRECTORY");
  cv::Mat image = cv::imread(argv[2]);
  if (image.empty()) throw std::runtime_error("bad image");
  double scale = 640.0 / std::max(image.rows, image.cols);
  int w = cvRound(image.cols * scale), h = cvRound(image.rows * scale);
  cv::Mat canvas(640, 640, CV_8UC3, cv::Scalar::all(114));
  cv::resize(image, canvas(cv::Rect((640-w)/2,(640-h)/2,w,h)), {w,h});
  cv::cvtColor(canvas, canvas, cv::COLOR_BGR2RGB);
  Context context;
  check(rknn_init(&context.value, argv[1], 0, 0, nullptr), "init");
  auto ctx = context.value;
  rknn_input_output_num io{};
  check(rknn_query(ctx,RKNN_QUERY_IN_OUT_NUM,&io,sizeof(io)), "counts");
  if (io.n_input!=1 || (io.n_output!=9 && io.n_output!=2))
    throw std::runtime_error("unexpected head count");
  rknn_tensor_attr in{};
  check(rknn_query(ctx,RKNN_QUERY_INPUT_ATTR,&in,sizeof(in)), "input");
  if (in.n_dims!=4 || in.fmt!=RKNN_TENSOR_NHWC || in.dims[0]!=1 ||
      in.dims[1]!=640 || in.dims[2]!=640 || in.dims[3]!=3)
    throw std::runtime_error("expected NHWC 640 RGB");
  rknn_input input{};
  input.type=RKNN_TENSOR_UINT8;
  input.fmt=RKNN_TENSOR_NHWC;
  input.size=640*640*3;
  input.buf=canvas.data;
  fs::path dir(argv[3]);
  if (!fs::create_directory(dir)) throw std::runtime_error("need new output directory");
  std::ofstream csv(dir/"timings.csv");
  csv.exceptions(std::ios::failbit|std::ios::badbit);
  csv<<"set_ms,run_ms,get_ms,release_ms,total_ms\n";
  std::vector<rknn_tensor_attr> attrs(io.n_output);
  for (unsigned i=0;i<io.n_output;++i) {
    auto& a=attrs[i];
    a.index=i;
    check(rknn_query(ctx,RKNN_QUERY_OUTPUT_ATTR,&a,sizeof(a)), "output");
    std::cout<<i<<" type="<<get_type_string(a.type)<<" zp="<<a.zp<<" scale="<<a.scale<<" dims=";
    for (unsigned j=0;j<a.n_dims;++j) std::cout<<a.dims[j]<<",";
    std::cout<<"\n";
  }
  auto ms=[](auto a,auto b){return std::chrono::duration<double,std::milli>(b-a).count();};
  for (int n=-10;n<100;++n) {
    std::vector<rknn_output> out(io.n_output);
    for (unsigned i=0;i<io.n_output;++i) out[i].index=i;
    auto a=Clock::now();
    check(rknn_inputs_set(ctx,1,&input),"set");
    auto b=Clock::now();
    check(rknn_run(ctx,nullptr),"run");
    auto c=Clock::now();
    check(rknn_outputs_get(ctx,io.n_output,out.data(),nullptr),"get");
    auto d=Clock::now();
    int rc=rknn_outputs_release(ctx,io.n_output,out.data());
    auto e=Clock::now();
    check(rc,"release");
    if(n>=0) csv<<ms(a,b)<<','<<ms(b,c)<<','<<ms(c,d)<<','<<ms(d,e)<<','<<ms(a,e)<<'\n';
  }
  csv.close();
  std::cout<<"completed=100\n";
  return 0;
} catch (const std::exception& e) {
  std::cerr<<e.what()<<"\n";
  return 1;
}
