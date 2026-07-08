include "map_builder.lua"
include "trajectory_builder.lua"
options = {
  map_builder = MAP_BUILDER,
  trajectory_builder = TRAJECTORY_BUILDER,
  map_frame = "map",
  tracking_frame = "base_link",
  published_frame = "odom",
  odom_frame = "odom",
  provide_odom_frame = false,
  publish_frame_projected_to_2d = false,
  use_pose_extrapolator = false,
  use_odometry = false,  -- 切断 odom 污染: full_bridge.py 死 reckoning 漂移让 /odom 在 cartographer_pose 上持续污染, 推车时 odom 飘 → cartographer_pose 飘 → scan matching 找不到约束
  use_nav_sat = false,
  use_landmarks = false,
  num_laser_scans = 1,
  num_multi_echo_laser_scans = 0,
  num_subdivisions_per_laser_scan = 1,
  num_point_clouds = 0,
  lookup_transform_timeout_sec = 3.0,  -- 修法 I: 容忍更大 TF 时序偏差,
  submap_publish_period_sec = 0.1,  -- /map 发布周期从 0.3s 提到 0.1s, 推车时地图更新更及时
  pose_publish_period_sec = 0.1,
  trajectory_publish_period_sec = 0.1,
  rangefinder_sampling_ratio = 1.,
  odometry_sampling_ratio = 0.1,  -- odom 权重 0.1 (10%): scan matching 主导, 减少 full_bridge.py 编码器噪声 + 修法 D 反号对 cartographer_pose 的污染
  -- ===== 修法: 推车时 (0.1 m/s × 6Hz scan = 1.6cm/帧) 必须让 scan matching 工作, 否则 cartographer_pose 静止, 地图不更新 =====
  -- motion_filter 默认 0.05m 太大, 慢推车每帧都 < 5cm, 全部被 motion_filter 拒绝, 推车时 cartographer_pose 不更新
  -- 改 max_distance_meters = 0.005 (5mm) 让每帧 1.6cm scan 通过, 同时降 max_angle 让转圈更严
  -- ===== 修法: 降 odom 权重到 0.1, scan matching 主导, 减少 full_bridge.py odom 漂移影响 =====
  -- 之前 0.3 还偏大, full_bridge.py 编码器噪声 + 反号 (修法 D) 让 odom x 反向 + t 漂移, cartographer 跟 odom 学坏了
  fixed_frame_pose_sampling_ratio = 1.,
  imu_sampling_ratio = 1.,
  landmarks_sampling_ratio = 1.,
}
MAP_BUILDER.use_trajectory_builder_2d = true
MAP_BUILDER.num_background_threads = 2
TRAJECTORY_BUILDER_2D.min_range = 0.05
TRAJECTORY_BUILDER_2D.max_range = 8.
TRAJECTORY_BUILDER_2D.missing_data_ray_length = 1.
TRAJECTORY_BUILDER_2D.use_imu_data = false
  TRAJECTORY_BUILDER_2D.num_accumulated_range_data = 1
  TRAJECTORY_BUILDER_2D.submaps.num_range_data = 5
TRAJECTORY_BUILDER_2D.submaps.grid_options_2d.resolution = 0.05
TRAJECTORY_BUILDER_2D.use_online_correlative_scan_matching = true
TRAJECTORY_BUILDER_2D.real_time_correlative_scan_matcher.linear_search_window = 0.1
TRAJECTORY_BUILDER_2D.real_time_correlative_scan_matcher.translation_delta_cost_weight = 10.
TRAJECTORY_BUILDER_2D.real_time_correlative_scan_matcher.rotation_delta_cost_weight = 1e-1
TRAJECTORY_BUILDER_2D.ceres_scan_matcher.ceres_solver_options.max_num_iterations = 50  -- 增大迭代次数, 推车慢时 scan 重叠度高, 多迭代让 scan matching 收敛更快
TRAJECTORY_BUILDER_2D.ceres_scan_matcher.ceres_solver_options.use_nonmonotonic_steps = true
TRAJECTORY_BUILDER_2D.motion_filter.max_angle_radians = math.rad(0.5)  -- 0.5° (默认 2° 太松, 慢速旋转累积噪声)
TRAJECTORY_BUILDER_2D.motion_filter.max_distance_meters = 0.005  -- 5mm (默认 50mm 太大, 推车 0.1m/s × 6Hz = 1.6cm/帧全部被过滤, 推车时 cartographer_pose 不更新)
POSE_GRAPH.optimization_problem.huber_scale = 1e2
-- ===== 修法: 关掉 pose graph batch optimization, cartographer_pose 每帧 scan matching 实时更新 =====
-- 原 optimize_every_n_nodes = 1 + max_num_final_iterations = 200 → cartographer_pose 30s 一次大跳变 → /odom topic 30s 才跟上
-- 改: optimize_every_n_nodes = 0 (不 batch optimize) + max_num_final_iterations = 0 (不 final optimize)
-- 代价: 失去 loop closure 检测 (单次 session 建图 OK, 多次 session 拼接地图不行)
-- 用户场景: 单次 session SLAM 建图, 实时 /odom 跟 cartographer_pose 比 loop closure 重要
POSE_GRAPH.optimize_every_n_nodes = 0
POSE_GRAPH.constraint_builder.min_score = 0.65
POSE_GRAPH.constraint_builder.global_localization_min_score = 0.6
POSE_GRAPH.max_num_final_iterations = 1
POSE_GRAPH.global_sampling_ratio = 0.05
return options
