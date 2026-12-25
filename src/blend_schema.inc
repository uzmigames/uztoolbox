// The structures and the members that blend_write.cpp fills, in our own order and nothing more: "name: type member; ...",
// a nested structure before the one that holds it. A .blend describes its own structures, so a reader of the format goes by
// the names. They were read from files saved by Blender (docs/blend-export.md), not taken from its source.
R"SCHEMA(
raw_data: 
ListBase: void *first; void *last
FileGlobal: char subvstr[4]; short subversion; short minversion; short minsubversion; bScreen *curscreen; Scene *curscene; ViewLayer *cur_view_layer; int fileflags; char filename[1024]; char colorspace_scene_linear_name[64]; float colorspace_scene_linear_to_xyz[3][3]
IDHash: char data[16]
ID: void *next; void *prev; ID *newid; Library *lib; AssetMetaData *asset_data; char name[258]; short flag; int tag; int us; int recalc; int session_uid; IDHash deep_hash; IDProperty *properties
Library: ID id; char name[1024]
bScreen: ID id; ListBase vertbase; ListBase edgebase; ListBase areabase; Scene *scene; short winid; short redraws_flag
vec2s: short x; short y
rcti: int xmin; int xmax; int ymin; int ymax
rctf: float xmin; float xmax; float ymin; float ymax
ScrVert: ScrVert *next; ScrVert *prev; vec2s vec
ScrEdge: ScrEdge *next; ScrEdge *prev; ScrVert *v1; ScrVert *v2
ScrArea: ScrArea *next; ScrArea *prev; ScrVert *v1; ScrVert *v2; ScrVert *v3; ScrVert *v4; rcti totrct; char spacetype; char butspacetype; short winx; short winy; char headertype; short region_active_win; ListBase spacedata; ListBase regionbase
ARegion: ARegion *next; ARegion *prev; rcti winrct; short winx; short winy; short regiontype; short alignment; short flag; void *regiondata
RegionView3D: float viewquat[4]; float dist; char persp; char view
View3DShading: char type; char prev_type; char color_type; short flag; char light; char cavity_type; char wire_color_type; char studio_light[256]; char lookdev_light[256]; char matcap[256]; float shadow_intensity; float single_color[3]; float studiolight_intensity; float studiolight_blur; float xray_alpha; float cavity_valley_factor; float cavity_ridge_factor; float background_color[3]; float curvature_ridge_factor; float curvature_valley_factor; int render_pass
View3DOverlay: int flag; int edit_flag; float normals_length; float normals_constant_screen_size; float texture_paint_mode_opacity; float vertex_paint_mode_opacity; float weight_paint_mode_opacity; float sculpt_mode_mask_opacity; float sculpt_mode_face_sets_opacity; float viewer_attribute_opacity; float bone_wire_alpha; float fade_alpha; float wireframe_threshold; float wireframe_opacity; float retopology_offset; float gpencil_paper_opacity; float gpencil_grid_opacity; float gpencil_fade_layer; float gpencil_grid_color[3]; float gpencil_grid_scale[2]; int gpencil_grid_subdivisions; float gpencil_vertex_paint_opacity; float sculpt_curves_cage_opacity
View3D: SpaceLink *next; SpaceLink *prev; char spacetype; float viewquat[4]; float dist; float bundle_size; char bundle_drawtype; char drawtype; char persp; char view; rctf render_border; int layact; short scenelock; short gp_flag; short flag; int flag2; float lens; float grid; float near; float far; char gizmo_flag; char gizmo_show_armature; char gizmo_show_empty; char gizmo_show_light; char gizmo_show_camera; char gridflag; short gridlines; short gridsubdiv; float vertex_opacity; short stereo3d_flag; char stereo3d_camera; float stereo3d_volume_alpha; float stereo3d_convergence_alpha; View3DShading shading; View3DOverlay overlay
wmWindowManager: ID id; ListBase windows; short file_saved
wmWindow: wmWindow *next; wmWindow *prev; Scene *scene; char view_layer_name[64]; WorkSpaceInstanceHook *workspace_hook; int winid; short sizex; short sizey
WorkSpaceInstanceHook: WorkSpace *active; WorkSpaceLayout *act_layout
WorkSpace: ID id; ListBase layouts; ListBase hook_layout_relations
WorkSpaceLayout: WorkSpaceLayout *next; WorkSpaceLayout *prev; bScreen *screen; char name[64]
WorkSpaceDataRelation: WorkSpaceDataRelation *next; WorkSpaceDataRelation *prev; void *parent; void *value; int parentid
IDPropertyData: void *pointer; ListBase group
IDProperty: IDProperty *next; IDProperty *prev; char type; short flag; char name[64]; IDPropertyData data; int len; int totallen
ColorManagedViewSettings: char look[64]; char view_transform[64]; float exposure; float gamma; float temperature; float tint
ColorManagedDisplaySettings: char display_device[64]
ImageFormatData: char imtype; char depth; char planes; char quality; char compress; char exr_codec; char exr_flag; ColorManagedViewSettings view_settings; ColorManagedDisplaySettings display_settings
FFMpegCodecData: int audio_bitrate; int audio_mixrate; int audio_channels; float audio_volume; int constant_rate_factor; int custom_constant_rate_factor; int ffmpeg_preset
BakeData: ImageFormatData im_format; char filepath[1024]; short width; short height; short margin; short flag; int pass_filter; char normal_swizzle[3]; char normal_space; char displacement_space
CurveMap: short totpoint; short flag; float range; float maxtable; float ext_in[2]; float ext_out[2]; CurveMapPoint *curve
CurveMapping: int flag; rctf curr; rctf clipr; CurveMap cm[4]; float white[3]; float bwmul[3]
RenderData: ImageFormatData im_format; FFMpegCodecData ffcodecdata; int cfra; int sfra; int efra; int images; int framapto; short threads; float framelen; int frame_step; short size; int xsch; int ysch; int tilex; int tiley; short planes; short imtype; short quality; int scemode; int mode; short frs_sec; rctf border; float xasp; float yasp; float ppm_factor; float ppm_base; float frs_sec_base; float gauss; int color_mgt_flag; float dither_intensity; short bake_flag; short bake_filter; int stamp; short stamp_font_id; float fg_stamp[4]; float bg_stamp[4]; char seq_prev_type; short simplify_subsurf; short simplify_subsurf_render; float simplify_particles; float simplify_particles_render; float simplify_volumes; int line_thickness_mode; float unit_line_thickness; char engine[32]; short anisotropic_filter; BakeData bake; ListBase views; float blurfac; CurveMapping mblur_shutter_curve; int compositor_device; int compositor_denoise_preview_quality; float time_jump_delta; int time_jump_unit
UvSculpt: int size; float strength; int8_t curve_preset
GP_Sculpt_Settings: float isect_threshold
UnifiedPaintSettings: int size; float unprojected_radius; float alpha; float weight; float secondary_color[3]; int input_samples
Paint: int flags; int num_input_samples; UnifiedPaintSettings unified_paint_settings
ImagePaintSettings: Paint paint; short seam_bleed; short normal_angle; short screen_grab_size[2]; float clone_alpha
ParticleBrushData: short size; short step; short count; float strength
ParticleEditSettings: short flag; short totrekey; short totaddkey; ParticleBrushData brush[7]; float emitterdist; int selectmode; int draw_step
CurvePaintSettings: char curve_type; char flag; short error_threshold; float radius_max; float corner_angle
MeshStatVis: char overhang_axis; float overhang_max; float thickness_max; char thickness_samples; float distort_min; float distort_max; float sharp_min; float sharp_max
ToolSettings: UvSculpt uvsculpt; float vgroup_weight; float doublimit; char object_flag; char selectmode; char uvcalc_flag; char uv_flag; char uv_selectmode; float uvcalc_margin; int uvcalc_iterations; float uvcalc_weight_factor; char uvcalc_weight_group[64]; char gpencil_v3d_align; char gpencil_v2d_align; char annotate_v3d_align; short annotate_thickness; GP_Sculpt_Settings gp_sculpt; ImagePaintSettings imapaint; ParticleEditSettings particle; float proportional_size; float select_thresh; short autokey_mode; char transform_pivot_point; char snap_node_mode; short snap_mode; short snap_uv_mode; short snap_anim_mode; short snap_playhead_mode; short snap_flag; short snap_flag_seq; short snap_flag_anim; char snap_transform_mode_flag; short snap_face_nearest_steps; char auto_normalize; char multipaint; char weightuser; short sculpt_paint_settings; int sculpt_paint_unified_size; float sculpt_paint_unified_unprojected_radius; float sculpt_paint_unified_alpha; UnifiedPaintSettings unified_paint_settings; CurvePaintSettings curve_paint_settings; MeshStatVis statvis; short snap_mode_tools; char plane_axis; float snap_angle_increment_2d; float snap_angle_increment_2d_precision; float snap_angle_increment_3d; float snap_angle_increment_3d_precision; short snap_step_seconds; short snap_step_frames; int playhead_snap_distance; uchar fix_to_cam_flag
UnitSettings: float scale_length; char system; char length_unit; char mass_unit; char time_unit
View3DCursor: float rotation_quaternion[4]; float rotation_axis[3]; short rotation_mode
DisplaySafeAreas: float title[2]; float action[2]; float title_center[2]; float action_center[2]
AudioData: int mixrate; float main; float speed_of_sound; float doppler_factor; int distance_model; float volume
TransformOrientationSlot: int index_custom
PhysicsSettings: float gravity[3]; int flag
CustomData_MeshMasks: uint64_t vmask; uint64_t emask; uint64_t lmask
ColorManagedColorspaceSettings: char name[64]; char interop_id[64]
RaytraceEEVEE: float screen_trace_quality; float screen_trace_thickness; float trace_max_roughness; int resolution_scale; int flag; int denoise_stages; float backface_radiance_scale
SceneEEVEE: int flag; int gi_diffuse_bounces; int gi_cubemap_resolution; int gi_visibility_resolution; int gi_irradiance_pool_size; int taa_samples; int taa_render_samples; float volumetric_start; float volumetric_end; int volumetric_tile_size; int volumetric_samples; float volumetric_sample_distribution; int volumetric_shadow_samples; int volumetric_ray_depth; float gtao_distance; float gtao_focus; int gtao_resolution; int fast_gi_step_count; int fast_gi_ray_count; float gtao_quality; float fast_gi_thickness_near; float bokeh_overblur; float bokeh_max_size; float bokeh_threshold; float bokeh_neighbor_max; int motion_blur_samples; int motion_blur_max; int motion_blur_steps; float motion_blur_shutter; float motion_blur_depth_scale; int shadow_cube_size; int shadow_pool_size; int shadow_ray_count; int shadow_step_count; float shadow_resolution_scale; float clamp_surface_indirect; float direct_light_intensity; float indirect_light_intensity; int ray_tracing_method; RaytraceEEVEE ray_tracing_options; float overscan; float light_threshold
SceneGpencil: float smaa_threshold; float smaa_threshold_render; int aa_samples; int motion_blur_steps
SceneDisplay: float light_direction[3]; float shadow_shift; float matcap_ssao_distance; float matcap_ssao_attenuation; int matcap_ssao_samples; char viewport_aa; char render_aa; View3DShading shading
Scene: ID id; View3DCursor cursor; int lay; int layact; ToolSettings *toolsettings; DisplaySafeAreas safe_areas; RenderData r; AudioData audio; TransformOrientationSlot orientation_slots[4]; UnitSettings unit; PhysicsSettings physics_settings; CustomData_MeshMasks customdata_mask; ColorManagedViewSettings view_settings; ColorManagedDisplaySettings display_settings; ColorManagedColorspaceSettings sequencer_colorspace_settings; ListBase view_layers; Collection *master_collection; SceneDisplay display; SceneEEVEE eevee; SceneGpencil grease_pencil_settings
FreestyleConfig: int mode; float sphere_radius; float crease_angle
ViewLayerEEVEE: float ambient_occlusion_distance; int denoising_pass_flags
ViewLayer: ViewLayer *next; ViewLayer *prev; char name[64]; short flag; ListBase object_bases; ListBase layer_collections; LayerCollection *active_collection; int layflag; int passflag; float pass_alpha_threshold; short cryptomatte_flag; short cryptomatte_levels; FreestyleConfig freestyle_config; ViewLayerEEVEE eevee
LayerCollection: LayerCollection *next; LayerCollection *prev; Collection *collection
Collection: ID id; ID *owner_id; ListBase gobject; uchar flag; int8_t color_tag
CollectionObject: CollectionObject *next; CollectionObject *prev; Object *ob
bAnimVizSettings: short path_step; short path_viewflag; short path_bakeflag; int path_bc; int path_ac
ObjectLineArt: float crease_threshold
)SCHEMA"
R"SCHEMA(
Object: ID id; AnimData *adt; short type; Object *parent; float parent_bone_head_tail_factor; bPose *pose; ID *data; bAnimVizSettings avs; ListBase modifiers; Material **mat; char *matbits; int totcol; int actcol; float size[3]; float dscale[3]; float quat[4]; float dquat[4]; float rotAxis[3]; float drotAxis[3]; float parentinv[4][4]; float constinv[4][4]; short flag; short protectflag; short trackflag; short upflag; char duplicator_visibility_flag; short col_group; short col_mask; short rotmode; char dt; char empty_drawtype; float empty_drawsize; float dupfacesca; float col[4]; float shadow_terminator_geometry_offset; ObjectLineArt lineart
AttributeStorage: Attribute *dna_attributes; int dna_attributes_num
CustomData: CustomDataLayer *layers; int totlayer; int maxlayer
Mesh: ID id; Material **mat; int totvert; int totedge; int totpoly; int totloop; int *poly_offset_indices; AttributeStorage attribute_storage; CustomData vdata; ListBase vertex_group_names; int attributes_active_index; int act_face; float size[3]; char texflag; char editflag; ushort flag; float remesh_voxel_size; int face_sets_color_default; char *active_color_attribute; char *default_color_attribute; char *active_uv_map_attribute; char *default_uv_map_attribute; short totcol; int8_t radial_symmetry[3]
Attribute: char *name; short data_type; int8_t domain; int8_t storage_type; void *data
AttributeArray: void *data; int64_t size
CustomDataLayer: int type; char name[68]; void *data
bDeformGroup: bDeformGroup *next; bDeformGroup *prev; char name[64]
MDeformVert: MDeformWeight *dw; int totweight; int flag
MDeformWeight: int def_nr; float weight
ModifierData: ModifierData *next; ModifierData *prev; int type; int mode; short flag; short ui_expand_flag; int persistent_uid; char name[64]
ArmatureModifierData: ModifierData modifier; short deformflag; Object *object
bArmature: ID id; ListBase bonebase; int flag; short deformflag; int layer
Bone: Bone *next; Bone *prev; Bone *parent; ListBase childbase; char name[64]; float roll; float head[3]; float tail[3]; float bone_mat[3][3]; int flag; float arm_head[3]; float arm_tail[3]; float arm_mat[4][4]; float arm_roll; float dist; float weight; float xwidth; float length; float zwidth; float rad_head; float rad_tail; float ease1; float ease2; float scale_in[3]; float scale_out[3]; float size[3]; short segments
bPose: ListBase chanbase
bPoseChannel: bPoseChannel *next; bPoseChannel *prev; char name[64]; bPoseChannel *parent; float loc[3]; float size[3]; float quat[4]; float rotAxis[3]; short rotmode
MaterialLineArt: char mat_occlusion
Material: ID id; float r; float g; float b; float a; float specr; float specg; float specb; float spec; float roughness; float metallic; char use_nodes; char pr_type; bNodeTree *nodetree; float alpha_threshold; char blend_shadow; char blend_flag; MaterialLineArt lineart
bNodeTree: ID id; ID *owner_id; char idname[64]; ListBase nodes; ListBase links; int type
NodeShaderNormalMap: int space; char uv_map[64]; char convention; char base
NodeCombSepColor: int8_t mode
TexMapping: float size[3]; char projx; char projy; char projz; float mat[4][4]; float max[3]
ColorMapping: float bright; float contrast; float saturation; float blend_color[3]
NodeTexBase: TexMapping tex_mapping; ColorMapping color_mapping
ImageUser: int frames; int sfra
NodeTexImage: NodeTexBase base; ImageUser iuser
bNode: bNode *next; bNode *prev; ListBase inputs; ListBase outputs; char name[64]; int identifier; int flag; char idname[64]; short type; short custom1; short custom2; ID *id; void *storage; float location[2]; float width; float height
bNodeSocket: bNodeSocket *next; bNodeSocket *prev; char identifier[64]; char name[64]; short type; short flag; short limit; short in_out; char idname[64]; void *default_value; bNodeLink *link
bNodeLink: bNodeLink *next; bNodeLink *prev; bNode *fromnode; bNode *tonode; bNodeSocket *fromsock; bNodeSocket *tosock; int flag
bNodeSocketValueFloat: float value; float min; float max
bNodeSocketValueRGBA: float value[4]
bNodeSocketValueVector: float value[4]; float min; float max; int dimensions
Image: ID id; char name[1024]; short source; short type; int gen_x; int gen_y; char gen_type; float aspx; float aspy; ColorManagedColorspaceSettings colorspace_settings; char alpha_mode; ListBase tiles
ImageTile: ImageTile *next; ImageTile *prev; int tile_number
AnimData: bAction *action; int slot_handle; char slot_name[258]; float act_influence
bAction: ID id; ActionLayer **layer_array; int layer_array_num; ActionSlot **slot_array; int slot_array_num; int last_slot_handle; ActionStripKeyframeData **strip_keyframe_data_array; int strip_keyframe_data_array_num; ListBase markers; int idroot; int flag; float frame_start; float frame_end
ActionSlot: char name[258]; short idtype; int handle
ActionLayer: char name[64]; float influence; ActionStrip **strip_array; int strip_array_num
ActionStrip: int8_t strip_type; int data_index; float frame_start; float frame_end; float frame_offset
ActionStripKeyframeData: ActionChannelBag **channelbag_array; int channelbag_array_num
ActionChannelBag: int slot_handle; int group_array_num; bActionGroup **group_array; int fcurve_array_num; FCurve **fcurve_array
bActionGroup: bActionGroup *next; bActionGroup *prev; ListBase channels; int fcurve_range_start; int fcurve_range_length; ActionChannelBag *channel_bag; int flag; char name[64]
FCurve: FCurve *next; FCurve *prev; bActionGroup *grp; BezTriple *bezt; int totvert; short flag; short extend; int array_index; char *rna_path
BezTriple: float vec[3][3]; char ipo; uchar h1; uchar h2; uchar f1; uchar f2; uchar f3; float back; float amplitude; float period
TimeMarker: TimeMarker *next; TimeMarker *prev; int frame; char name[64]
SceneRenderView: SceneRenderView *next; SceneRenderView *prev; char name[64]; char suffix[64]
CurveMapPoint: float x; float y; short flag
)SCHEMA"
