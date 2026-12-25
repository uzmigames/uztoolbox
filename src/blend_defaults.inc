// The settings of an untouched scene, object, mesh and rig as Blender 5.3 saves them, every value that is not zero: "structure", then
// "  member values". Observed in a file saved here and written down by Docs/analysis/blender-free/scripts/blend_scene_defaults.py.
// Without them the file opens, but Cycles crashes on the missing shutter curve and the tools start with zeros (docs/blend-export.md).
R"DEFAULTS(
Scene
  cursor.rotation_quaternion 1 0 0 0
  cursor.rotation_axis 0 1 0
  cursor.rotation_mode 1
  safe_areas.title 0.1 0.05
  safe_areas.action 0.035 0.035
  safe_areas.title_center 0.175 0.05
  safe_areas.action_center 0.15 0.05
  r.im_format.imtype 17
  r.im_format.depth 2
  r.im_format.planes 32
  r.im_format.quality 90
  r.im_format.compress 15
  r.im_format.exr_codec 2
  r.im_format.exr_flag 1
  r.im_format.view_settings.look "None"
  r.im_format.view_settings.view_transform "Standard"
  r.im_format.view_settings.gamma 1
  r.im_format.display_settings.display_device "sRGB"
  r.ffcodecdata.audio_bitrate 192
  r.ffcodecdata.audio_mixrate 48000
  r.ffcodecdata.audio_channels 2
  r.ffcodecdata.audio_volume 1
  r.ffcodecdata.constant_rate_factor -1
  r.ffcodecdata.custom_constant_rate_factor 23
  r.ffcodecdata.ffmpeg_preset 10
  r.images 100
  r.framapto 100
  r.threads 1
  r.framelen 1
  r.frame_step 1
  r.size 100
  r.xsch 1920
  r.ysch 1080
  r.tilex 64
  r.tiley 64
  r.planes 24
  r.imtype 17
  r.quality 90
  r.scemode 4194385
  r.mode 268435457
  r.border.xmax 1
  r.border.ymax 1
  r.xasp 1
  r.yasp 1
  r.ppm_factor 72
  r.ppm_base 0.0254
  r.gauss 1.5
  r.color_mgt_flag 1
  r.dither_intensity 1
  r.bake_flag 1
  r.bake_filter 16
  r.stamp 1311
  r.stamp_font_id 12
  r.fg_stamp 0.8 0.8 0.8 1
  r.bg_stamp 0 0 0 0.25
  r.seq_prev_type 3
  r.simplify_subsurf 6
  r.simplify_subsurf_render 6
  r.simplify_particles 1
  r.simplify_particles_render 1
  r.simplify_volumes 1
  r.line_thickness_mode 1
  r.unit_line_thickness 1
  r.engine "BLENDER_EEVEE"
  r.anisotropic_filter 2
  r.bake.im_format.imtype 17
  r.bake.im_format.depth 2
  r.bake.im_format.planes 32
  r.bake.im_format.quality 90
  r.bake.im_format.compress 15
  r.bake.im_format.exr_flag 1
  r.bake.im_format.view_settings.look "None"
  r.bake.im_format.view_settings.view_transform "Standard"
  r.bake.im_format.view_settings.gamma 1
  r.bake.im_format.display_settings.display_device "sRGB"
  r.bake.filepath "//"
  r.bake.width 512
  r.bake.height 512
  r.bake.margin 16
  r.bake.flag 1
  r.bake.pass_filter -1
  r.bake.normal_swizzle 0 1 2
  r.bake.normal_space 3
  r.bake.displacement_space 2
  r.blurfac 0.5
  r.mblur_shutter_curve.flag 17
  r.mblur_shutter_curve.curr.xmax 1
  r.mblur_shutter_curve.curr.ymax 1
  r.mblur_shutter_curve.clipr.xmax 1
  r.mblur_shutter_curve.clipr.ymax 1
  r.mblur_shutter_curve.cm[0].totpoint 3
  r.mblur_shutter_curve.cm[0].flag 1
  r.mblur_shutter_curve.cm[0].range 256
  r.mblur_shutter_curve.cm[0].maxtable 1
  r.mblur_shutter_curve.cm[0].ext_in -0.70710677 -0.70710677
  r.mblur_shutter_curve.cm[0].ext_out -0.7071068 -0.7071068
  r.mblur_shutter_curve.white 1 1 1
  r.mblur_shutter_curve.bwmul 1 1 1
  r.compositor_device 1
  r.compositor_denoise_preview_quality 1
  r.time_jump_delta 1
  r.time_jump_unit 1
  audio.mixrate 44100
  audio.main 1
  audio.speed_of_sound 343.3
  audio.doppler_factor 1
  audio.distance_model 2
  audio.volume 1
  orientation_slots[0].index_custom -1
  orientation_slots[1].index_custom -1
  orientation_slots[2].index_custom -1
  orientation_slots[3].index_custom -1
  unit.scale_length 1
  unit.system 1
  unit.length_unit 3
  unit.mass_unit 2
  unit.time_unit 3
  physics_settings.gravity 0 0 -9.81
  physics_settings.flag 1
  customdata_mask.vmask 281474976710656
  customdata_mask.emask 70368744177664
  customdata_mask.lmask 2048
  view_settings.look "None"
  view_settings.view_transform "AgX"
  view_settings.gamma 1
  view_settings.temperature 6.5e+03
  view_settings.tint 1e+01
  display_settings.display_device "sRGB"
  sequencer_colorspace_settings.name "sRGB"
  sequencer_colorspace_settings.interop_id "srgb_rec709_display"
  eevee.flag 286328930
  eevee.gi_diffuse_bounces 3
  eevee.gi_cubemap_resolution 512
  eevee.gi_visibility_resolution 32
  eevee.gi_irradiance_pool_size 16
  eevee.taa_samples 16
  eevee.taa_render_samples 64
  eevee.volumetric_start 0.1
  eevee.volumetric_end 1e+02
  eevee.volumetric_tile_size 8
  eevee.volumetric_samples 64
  eevee.volumetric_sample_distribution 0.8
  eevee.volumetric_shadow_samples 16
  eevee.volumetric_ray_depth 16
  eevee.gtao_distance 0.2
  eevee.gtao_focus 0.05
  eevee.gtao_resolution 2
  eevee.fast_gi_step_count 8
  eevee.fast_gi_ray_count 2
  eevee.gtao_quality 0.25
  eevee.fast_gi_thickness_near 0.1
  eevee.bokeh_overblur 5
  eevee.bokeh_max_size 1e+02
  eevee.bokeh_threshold 1
  eevee.bokeh_neighbor_max 1e+01
  eevee.motion_blur_samples 8
  eevee.motion_blur_max 32
  eevee.motion_blur_steps 1
  eevee.motion_blur_shutter 0.5
  eevee.motion_blur_depth_scale 1e+02
  eevee.shadow_cube_size 512
  eevee.shadow_pool_size 512
  eevee.shadow_ray_count 1
  eevee.shadow_step_count 6
  eevee.shadow_resolution_scale 1
  eevee.clamp_surface_indirect 1e+01
  eevee.direct_light_intensity 1
  eevee.indirect_light_intensity 1
  eevee.ray_tracing_method 1
  eevee.ray_tracing_options.screen_trace_quality 0.25
  eevee.ray_tracing_options.screen_trace_thickness 0.1
  eevee.ray_tracing_options.trace_max_roughness 0.5
  eevee.ray_tracing_options.resolution_scale 2
  eevee.ray_tracing_options.flag 3
  eevee.ray_tracing_options.denoise_stages 7
  eevee.ray_tracing_options.backface_radiance_scale 0.25
  eevee.overscan 3
  eevee.light_threshold 0.01
  grease_pencil_settings.smaa_threshold 1
  grease_pencil_settings.smaa_threshold_render 0.25
  grease_pencil_settings.aa_samples 8
  grease_pencil_settings.motion_blur_steps 8
ToolSettings
  uvsculpt.size 100
  uvsculpt.strength 1
  uvsculpt.curve_preset 1
  vgroup_weight 1
  doublimit 0.001
  object_flag 1
  selectmode 1
  uvcalc_flag 5
  uv_flag 1
  uv_selectmode 1
  uvcalc_margin 0.001
  uvcalc_iterations 10
  uvcalc_weight_factor 1
  uvcalc_weight_group "uv_importance"
  gpencil_v3d_align 1
  gpencil_v2d_align 33
  annotate_v3d_align 33
  annotate_thickness 3
  gp_sculpt.isect_threshold 0.1
  imapaint.paint.flags 1
  imapaint.paint.num_input_samples 1
  imapaint.paint.unified_paint_settings.size 100
  imapaint.paint.unified_paint_settings.unprojected_radius 0.58
  imapaint.paint.unified_paint_settings.alpha 0.5
  imapaint.paint.unified_paint_settings.weight 0.5
  imapaint.paint.unified_paint_settings.secondary_color 1 1 1
  imapaint.paint.unified_paint_settings.input_samples 1
  imapaint.seam_bleed 2
  imapaint.normal_angle 80
  imapaint.screen_grab_size 512 512
  imapaint.clone_alpha 0.5
  particle.flag 7
  particle.totrekey 5
  particle.totaddkey 5
  particle.brush[0].size 50
  particle.brush[0].step 10
  particle.brush[0].count 10
  particle.brush[0].strength 0.5
  particle.brush[1].size 50
  particle.brush[1].step 10
  particle.brush[1].count 10
  particle.brush[1].strength 1
  particle.brush[2].size 50
  particle.brush[2].step 10
  particle.brush[2].count 10
  particle.brush[2].strength 0.5
  particle.brush[3].size 50
  particle.brush[3].step 10
  particle.brush[3].count 10
  particle.brush[3].strength 0.5
  particle.brush[4].size 50
  particle.brush[4].step 10
  particle.brush[4].count 10
  particle.brush[4].strength 0.5
  particle.brush[5].size 50
  particle.brush[5].step 10
  particle.brush[5].count 10
  particle.brush[5].strength 0.5
  particle.brush[6].size 50
  particle.brush[6].step 10
  particle.brush[6].count 10
  particle.brush[6].strength 0.5
  particle.emitterdist 0.25
  particle.selectmode 1
  particle.draw_step 2
  proportional_size 1
  select_thresh 0.01
  autokey_mode 2
  transform_pivot_point 3
  snap_node_mode -128
  snap_mode 256
  snap_uv_mode 256
  snap_anim_mode 1
  snap_playhead_mode 24
  snap_flag 768
  snap_flag_seq 1
  snap_flag_anim 1
  snap_transform_mode_flag 1
  snap_face_nearest_steps 1
  auto_normalize 1
  multipaint 1
  weightuser 1
  sculpt_paint_settings 17
  sculpt_paint_unified_size 35
  sculpt_paint_unified_unprojected_radius 0.9756744
  sculpt_paint_unified_alpha 0.5
  unified_paint_settings.size 100
  unified_paint_settings.unprojected_radius 0.58041495
  unified_paint_settings.alpha 0.5
  unified_paint_settings.weight 1
  unified_paint_settings.secondary_color 1 1 1
  unified_paint_settings.input_samples 1
  curve_paint_settings.curve_type 1
  curve_paint_settings.flag 1
  curve_paint_settings.error_threshold 8
  curve_paint_settings.radius_max 1
  curve_paint_settings.corner_angle 1.2217305
  statvis.overhang_axis 5
  statvis.overhang_max 0.7853982
  statvis.thickness_max 0.1
  statvis.thickness_samples 1
  statvis.distort_min 0.08726646
  statvis.distort_max 0.7853982
  statvis.sharp_min 1.5707964
  statvis.sharp_max 3.1415927
  snap_mode_tools 2111
  plane_axis 2
  snap_angle_increment_2d 0.08726646
  snap_angle_increment_2d_precision 0.017453292
  snap_angle_increment_3d 0.08726646
  snap_angle_increment_3d_precision 0.017453292
  snap_step_seconds 1
  snap_step_frames 2
  playhead_snap_distance 20
  fix_to_cam_flag 7
ViewLayer
  flag 5
  layflag 32767
  passflag 1
  pass_alpha_threshold 0.5
  cryptomatte_flag 8
  cryptomatte_levels 6
  freestyle_config.mode 2
  freestyle_config.sphere_radius 0.1
  freestyle_config.crease_angle 2.3462472
  eevee.ambient_occlusion_distance 1e+01
  eevee.denoising_pass_flags 2
Object
  parent_bone_head_tail_factor 1
  avs.path_step 1
  avs.path_bc 10
  avs.path_ac 10
  dscale 1 1 1
  quat 1 0 0 0
  dquat 1 0 0 0
  rotAxis 0 1 0
  drotAxis 0 1 0
  col_group 1
  col_mask -1
  rotmode 1
  dt 5
  dupfacesca 1
  col 1 1 1 1
  shadow_terminator_geometry_offset 0.1
  lineart.crease_threshold 2.443461
Mesh
  act_face -1
  face_sets_color_default 1
  radial_symmetry 1 1 1
bArmature
  flag 2048
  deformflag 3
  layer 1
Material
  spec 0.5
  use_nodes 1
  pr_type 1
  blend_shadow 1
  lineart.mat_occlusion 1
View3D
  spacetype 1
  bundle_size 0.2
  bundle_drawtype 2
  drawtype 3
  render_border.xmax 1
  render_border.ymax 1
  layact 1
  scenelock 1
  gp_flag 4
  flag 2056
  lens 5e+01
  grid 1
  near 0.01
  far 1e+03
  gizmo_flag 1
  gizmo_show_armature 3
  gizmo_show_empty 3
  gizmo_show_light 3
  gizmo_show_camera 5
  gridflag 16
  gridlines 16
  gridsubdiv 10
  vertex_opacity 1
  stereo3d_flag 2
  stereo3d_camera 2
  stereo3d_volume_alpha 0.05
  stereo3d_convergence_alpha 0.15
  shading.type 3
  shading.prev_type 3
  shading.flag 12561
  shading.light 1
  shading.cavity_type 1
  shading.wire_color_type 2
  shading.studio_light "Default"
  shading.lookdev_light "Default"
  shading.shadow_intensity 0.5
  shading.single_color 0.8 0.8 0.8
  shading.studiolight_intensity 1
  shading.studiolight_blur 0.5
  shading.xray_alpha 0.5
  shading.cavity_valley_factor 1
  shading.cavity_ridge_factor 1
  shading.background_color 0.05 0.05 0.05
  shading.curvature_ridge_factor 1
  shading.curvature_valley_factor 1
  shading.render_pass 1
  overlay.flag 124448
  overlay.edit_flag 1064768
  overlay.normals_length 0.1
  overlay.normals_constant_screen_size 7
  overlay.texture_paint_mode_opacity 1
  overlay.vertex_paint_mode_opacity 1
  overlay.weight_paint_mode_opacity 1
  overlay.sculpt_mode_mask_opacity 0.75
  overlay.sculpt_mode_face_sets_opacity 1
  overlay.viewer_attribute_opacity 1
  overlay.bone_wire_alpha 1
  overlay.fade_alpha 0.4
  overlay.wireframe_threshold 0.5
  overlay.wireframe_opacity 1
  overlay.retopology_offset 0.01
  overlay.gpencil_paper_opacity 0.5
  overlay.gpencil_grid_opacity 0.5
  overlay.gpencil_fade_layer 0.5
  overlay.gpencil_grid_color 0.5 0.5 0.5
  overlay.gpencil_grid_scale 1 1
  overlay.gpencil_grid_subdivisions 4
  overlay.gpencil_vertex_paint_opacity 1
  overlay.sculpt_curves_cage_opacity 0.5
)DEFAULTS"
