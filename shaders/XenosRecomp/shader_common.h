#ifndef SHADER_COMMON_H_INCLUDED
#define SHADER_COMMON_H_INCLUDED

#define SPEC_CONSTANT_R11G11B10_NORMAL  (1 << 0)
#define SPEC_CONSTANT_ALPHA_TEST        (1 << 1)
#define SPEC_CONSTANT_CONSTANTS_UBO    (1 << 8)
#define SPEC_CONSTANT_INV_TEX_SIZE    (1 << 9)
#define SPEC_CONSTANT_BLEND_SKIP_ALPHA (1 << 10)
#define SPEC_CONSTANT_BLEND_SKIP_ZERO  (1 << 11)
#define SPEC_CONSTANT_STRUCTURED_CF    (1 << 12)
#define SPEC_CONSTANT_TEXCOORDS_UNSWAPPED (1 << 5)
#define SPEC_CONSTANT_NO_TEXTURE_SIGNS (1 << 6)
#define SPEC_CONSTANT_IDENTITY_REMAP   (1 << 13)
#define SPEC_CONSTANT_VERTEX_INDEX_UNUSED (1 << 19)
#define SPEC_CONSTANT_VFETCH_WORDWISE (1 << 7)
#define SPEC_CONSTANT_SHORT_CIRCUIT (1 << 3)
#define SPEC_CONSTANT_PRED_BRANCHES (1 << 2)
#define SPEC_CONSTANT_PRED_BRANCHES_PS (1 << 4)
#define SPEC_CONSTANT_EARLY_ALPHA      (1 << 23)
#define SPEC_CONSTANT_ALPHA_FUNC_SHIFT  16
#define SPEC_CONSTANT_ALPHA_FUNC_MASK   (7 << 16)

#define SPEC2_CLAMP_IMMEDIATE    (1u << 0)
#define SPEC2_SIGN_MASK_ALWAYS   (1u << 1)
#define SPEC2_OUTPUTS_WRITE_ZERO (1u << 2)
#define SPEC2_BONES_SELECT       (1u << 3)
#define SPEC2_LITERALS_IMMEDIATE (1u << 4)

#ifdef UNLEASHED_RECOMP
    #define SPEC_CONSTANT_BICUBIC_GI_FILTER (1 << 2)
    #define SPEC_CONSTANT_ALPHA_TO_COVERAGE (1 << 3)
    #define SPEC_CONSTANT_REVERSE_Z         (1 << 4)
#endif

#if !defined(__cplusplus) || defined(__INTELLISENSE__)

#define FLT_MIN asfloat(0xff7fffff)
#define FLT_MAX asfloat(0x7f7fffff)

#ifdef __spirv__

struct PushConstants
{
    uint64_t VertexShaderConstants;
    uint64_t PixelShaderConstants;
    uint64_t SharedConstants;
};

[[vk::push_constant]] ConstantBuffer<PushConstants> g_PushConstants;

struct MassEffectBlockVs { float4 v[256]; };
struct MassEffectBlockPs { float4 v[256]; };
struct MassEffectSharedBlock { float4 v[50]; };
[[vk::binding(0, 4)]] ConstantBuffer<MassEffectBlockVs> g_UboVertex;
[[vk::binding(1, 4)]] ConstantBuffer<MassEffectBlockPs> g_UboPixel;
[[vk::binding(2, 4)]] ConstantBuffer<MassEffectSharedBlock> g_UboShared;
#define MASSEFFECT_UBO true
#define MASSEFFECT_SHARED_UINT(B)  asuint(g_UboShared.v[(B) / 16][((B) % 16) / 4])
#define MASSEFFECT_SHARED_FLOAT(B) g_UboShared.v[(B) / 16][((B) % 16) / 4]

#define g_Booleans                 (MASSEFFECT_UBO ? MASSEFFECT_SHARED_UINT(256) : vk::RawBufferLoad<uint>(g_PushConstants.SharedConstants + 256))
#define g_BoolWord(I)              (MASSEFFECT_UBO ? MASSEFFECT_SHARED_UINT(488 + (I) * 4) : vk::RawBufferLoad<uint>(g_PushConstants.SharedConstants + 488 + (I) * 4))
#define BANJO_BOOL_RT(A)           ((g_BoolWord((A) >> 5) >> ((A) & 31)) & 1)
[[vk::constant_id(1000)]] const uint BANJO_BOOL_SPEC_0 = 2;
[[vk::constant_id(1001)]] const uint BANJO_BOOL_SPEC_1 = 2;
[[vk::constant_id(1002)]] const uint BANJO_BOOL_SPEC_2 = 2;
[[vk::constant_id(1003)]] const uint BANJO_BOOL_SPEC_3 = 2;
[[vk::constant_id(1004)]] const uint BANJO_BOOL_SPEC_4 = 2;
[[vk::constant_id(1005)]] const uint BANJO_BOOL_SPEC_5 = 2;
[[vk::constant_id(1006)]] const uint BANJO_BOOL_SPEC_6 = 2;
[[vk::constant_id(1007)]] const uint BANJO_BOOL_SPEC_7 = 2;
[[vk::constant_id(1008)]] const uint BANJO_BOOL_SPEC_8 = 2;
[[vk::constant_id(1009)]] const uint BANJO_BOOL_SPEC_9 = 2;
[[vk::constant_id(1010)]] const uint BANJO_BOOL_SPEC_10 = 2;
[[vk::constant_id(1011)]] const uint BANJO_BOOL_SPEC_11 = 2;
[[vk::constant_id(1012)]] const uint BANJO_BOOL_SPEC_12 = 2;
[[vk::constant_id(1013)]] const uint BANJO_BOOL_SPEC_13 = 2;
[[vk::constant_id(1014)]] const uint BANJO_BOOL_SPEC_14 = 2;
[[vk::constant_id(1015)]] const uint BANJO_BOOL_SPEC_15 = 2;
[[vk::constant_id(1016)]] const uint BANJO_BOOL_SPEC_16 = 2;
[[vk::constant_id(1017)]] const uint BANJO_BOOL_SPEC_17 = 2;
[[vk::constant_id(1018)]] const uint BANJO_BOOL_SPEC_18 = 2;
[[vk::constant_id(1019)]] const uint BANJO_BOOL_SPEC_19 = 2;
[[vk::constant_id(1020)]] const uint BANJO_BOOL_SPEC_20 = 2;
[[vk::constant_id(1021)]] const uint BANJO_BOOL_SPEC_21 = 2;
[[vk::constant_id(1022)]] const uint BANJO_BOOL_SPEC_22 = 2;
[[vk::constant_id(1023)]] const uint BANJO_BOOL_SPEC_23 = 2;
[[vk::constant_id(1024)]] const uint BANJO_BOOL_SPEC_24 = 2;
[[vk::constant_id(1025)]] const uint BANJO_BOOL_SPEC_25 = 2;
[[vk::constant_id(1026)]] const uint BANJO_BOOL_SPEC_26 = 2;
[[vk::constant_id(1027)]] const uint BANJO_BOOL_SPEC_27 = 2;
[[vk::constant_id(1028)]] const uint BANJO_BOOL_SPEC_28 = 2;
[[vk::constant_id(1029)]] const uint BANJO_BOOL_SPEC_29 = 2;
[[vk::constant_id(1030)]] const uint BANJO_BOOL_SPEC_30 = 2;
[[vk::constant_id(1031)]] const uint BANJO_BOOL_SPEC_31 = 2;
[[vk::constant_id(1032)]] const uint BANJO_BOOL_SPEC_32 = 2;
[[vk::constant_id(1033)]] const uint BANJO_BOOL_SPEC_33 = 2;
[[vk::constant_id(1034)]] const uint BANJO_BOOL_SPEC_34 = 2;
[[vk::constant_id(1035)]] const uint BANJO_BOOL_SPEC_35 = 2;
[[vk::constant_id(1036)]] const uint BANJO_BOOL_SPEC_36 = 2;
[[vk::constant_id(1037)]] const uint BANJO_BOOL_SPEC_37 = 2;
[[vk::constant_id(1038)]] const uint BANJO_BOOL_SPEC_38 = 2;
[[vk::constant_id(1039)]] const uint BANJO_BOOL_SPEC_39 = 2;
[[vk::constant_id(1040)]] const uint BANJO_BOOL_SPEC_40 = 2;
[[vk::constant_id(1041)]] const uint BANJO_BOOL_SPEC_41 = 2;
[[vk::constant_id(1042)]] const uint BANJO_BOOL_SPEC_42 = 2;
[[vk::constant_id(1043)]] const uint BANJO_BOOL_SPEC_43 = 2;
[[vk::constant_id(1044)]] const uint BANJO_BOOL_SPEC_44 = 2;
[[vk::constant_id(1045)]] const uint BANJO_BOOL_SPEC_45 = 2;
[[vk::constant_id(1046)]] const uint BANJO_BOOL_SPEC_46 = 2;
[[vk::constant_id(1047)]] const uint BANJO_BOOL_SPEC_47 = 2;
[[vk::constant_id(1048)]] const uint BANJO_BOOL_SPEC_48 = 2;
[[vk::constant_id(1049)]] const uint BANJO_BOOL_SPEC_49 = 2;
[[vk::constant_id(1050)]] const uint BANJO_BOOL_SPEC_50 = 2;
[[vk::constant_id(1051)]] const uint BANJO_BOOL_SPEC_51 = 2;
[[vk::constant_id(1052)]] const uint BANJO_BOOL_SPEC_52 = 2;
[[vk::constant_id(1053)]] const uint BANJO_BOOL_SPEC_53 = 2;
[[vk::constant_id(1054)]] const uint BANJO_BOOL_SPEC_54 = 2;
[[vk::constant_id(1055)]] const uint BANJO_BOOL_SPEC_55 = 2;
[[vk::constant_id(1056)]] const uint BANJO_BOOL_SPEC_56 = 2;
[[vk::constant_id(1057)]] const uint BANJO_BOOL_SPEC_57 = 2;
[[vk::constant_id(1058)]] const uint BANJO_BOOL_SPEC_58 = 2;
[[vk::constant_id(1059)]] const uint BANJO_BOOL_SPEC_59 = 2;
[[vk::constant_id(1060)]] const uint BANJO_BOOL_SPEC_60 = 2;
[[vk::constant_id(1061)]] const uint BANJO_BOOL_SPEC_61 = 2;
[[vk::constant_id(1062)]] const uint BANJO_BOOL_SPEC_62 = 2;
[[vk::constant_id(1063)]] const uint BANJO_BOOL_SPEC_63 = 2;
[[vk::constant_id(1064)]] const uint BANJO_BOOL_SPEC_64 = 2;
[[vk::constant_id(1065)]] const uint BANJO_BOOL_SPEC_65 = 2;
[[vk::constant_id(1066)]] const uint BANJO_BOOL_SPEC_66 = 2;
[[vk::constant_id(1067)]] const uint BANJO_BOOL_SPEC_67 = 2;
[[vk::constant_id(1068)]] const uint BANJO_BOOL_SPEC_68 = 2;
[[vk::constant_id(1069)]] const uint BANJO_BOOL_SPEC_69 = 2;
[[vk::constant_id(1070)]] const uint BANJO_BOOL_SPEC_70 = 2;
[[vk::constant_id(1071)]] const uint BANJO_BOOL_SPEC_71 = 2;
[[vk::constant_id(1072)]] const uint BANJO_BOOL_SPEC_72 = 2;
[[vk::constant_id(1073)]] const uint BANJO_BOOL_SPEC_73 = 2;
[[vk::constant_id(1074)]] const uint BANJO_BOOL_SPEC_74 = 2;
[[vk::constant_id(1075)]] const uint BANJO_BOOL_SPEC_75 = 2;
[[vk::constant_id(1076)]] const uint BANJO_BOOL_SPEC_76 = 2;
[[vk::constant_id(1077)]] const uint BANJO_BOOL_SPEC_77 = 2;
[[vk::constant_id(1078)]] const uint BANJO_BOOL_SPEC_78 = 2;
[[vk::constant_id(1079)]] const uint BANJO_BOOL_SPEC_79 = 2;
[[vk::constant_id(1080)]] const uint BANJO_BOOL_SPEC_80 = 2;
[[vk::constant_id(1081)]] const uint BANJO_BOOL_SPEC_81 = 2;
[[vk::constant_id(1082)]] const uint BANJO_BOOL_SPEC_82 = 2;
[[vk::constant_id(1083)]] const uint BANJO_BOOL_SPEC_83 = 2;
[[vk::constant_id(1084)]] const uint BANJO_BOOL_SPEC_84 = 2;
[[vk::constant_id(1085)]] const uint BANJO_BOOL_SPEC_85 = 2;
[[vk::constant_id(1086)]] const uint BANJO_BOOL_SPEC_86 = 2;
[[vk::constant_id(1087)]] const uint BANJO_BOOL_SPEC_87 = 2;
[[vk::constant_id(1088)]] const uint BANJO_BOOL_SPEC_88 = 2;
[[vk::constant_id(1089)]] const uint BANJO_BOOL_SPEC_89 = 2;
[[vk::constant_id(1090)]] const uint BANJO_BOOL_SPEC_90 = 2;
[[vk::constant_id(1091)]] const uint BANJO_BOOL_SPEC_91 = 2;
[[vk::constant_id(1092)]] const uint BANJO_BOOL_SPEC_92 = 2;
[[vk::constant_id(1093)]] const uint BANJO_BOOL_SPEC_93 = 2;
[[vk::constant_id(1094)]] const uint BANJO_BOOL_SPEC_94 = 2;
[[vk::constant_id(1095)]] const uint BANJO_BOOL_SPEC_95 = 2;
[[vk::constant_id(1096)]] const uint BANJO_BOOL_SPEC_96 = 2;
[[vk::constant_id(1097)]] const uint BANJO_BOOL_SPEC_97 = 2;
[[vk::constant_id(1098)]] const uint BANJO_BOOL_SPEC_98 = 2;
[[vk::constant_id(1099)]] const uint BANJO_BOOL_SPEC_99 = 2;
[[vk::constant_id(1100)]] const uint BANJO_BOOL_SPEC_100 = 2;
[[vk::constant_id(1101)]] const uint BANJO_BOOL_SPEC_101 = 2;
[[vk::constant_id(1102)]] const uint BANJO_BOOL_SPEC_102 = 2;
[[vk::constant_id(1103)]] const uint BANJO_BOOL_SPEC_103 = 2;
[[vk::constant_id(1104)]] const uint BANJO_BOOL_SPEC_104 = 2;
[[vk::constant_id(1105)]] const uint BANJO_BOOL_SPEC_105 = 2;
[[vk::constant_id(1106)]] const uint BANJO_BOOL_SPEC_106 = 2;
[[vk::constant_id(1107)]] const uint BANJO_BOOL_SPEC_107 = 2;
[[vk::constant_id(1108)]] const uint BANJO_BOOL_SPEC_108 = 2;
[[vk::constant_id(1109)]] const uint BANJO_BOOL_SPEC_109 = 2;
[[vk::constant_id(1110)]] const uint BANJO_BOOL_SPEC_110 = 2;
[[vk::constant_id(1111)]] const uint BANJO_BOOL_SPEC_111 = 2;
[[vk::constant_id(1112)]] const uint BANJO_BOOL_SPEC_112 = 2;
[[vk::constant_id(1113)]] const uint BANJO_BOOL_SPEC_113 = 2;
[[vk::constant_id(1114)]] const uint BANJO_BOOL_SPEC_114 = 2;
[[vk::constant_id(1115)]] const uint BANJO_BOOL_SPEC_115 = 2;
[[vk::constant_id(1116)]] const uint BANJO_BOOL_SPEC_116 = 2;
[[vk::constant_id(1117)]] const uint BANJO_BOOL_SPEC_117 = 2;
[[vk::constant_id(1118)]] const uint BANJO_BOOL_SPEC_118 = 2;
[[vk::constant_id(1119)]] const uint BANJO_BOOL_SPEC_119 = 2;
[[vk::constant_id(1120)]] const uint BANJO_BOOL_SPEC_120 = 2;
[[vk::constant_id(1121)]] const uint BANJO_BOOL_SPEC_121 = 2;
[[vk::constant_id(1122)]] const uint BANJO_BOOL_SPEC_122 = 2;
[[vk::constant_id(1123)]] const uint BANJO_BOOL_SPEC_123 = 2;
[[vk::constant_id(1124)]] const uint BANJO_BOOL_SPEC_124 = 2;
[[vk::constant_id(1125)]] const uint BANJO_BOOL_SPEC_125 = 2;
[[vk::constant_id(1126)]] const uint BANJO_BOOL_SPEC_126 = 2;
[[vk::constant_id(1127)]] const uint BANJO_BOOL_SPEC_127 = 2;
[[vk::constant_id(1128)]] const uint BANJO_BOOL_SPEC_128 = 2;
[[vk::constant_id(1129)]] const uint BANJO_BOOL_SPEC_129 = 2;
[[vk::constant_id(1130)]] const uint BANJO_BOOL_SPEC_130 = 2;
[[vk::constant_id(1131)]] const uint BANJO_BOOL_SPEC_131 = 2;
[[vk::constant_id(1132)]] const uint BANJO_BOOL_SPEC_132 = 2;
[[vk::constant_id(1133)]] const uint BANJO_BOOL_SPEC_133 = 2;
[[vk::constant_id(1134)]] const uint BANJO_BOOL_SPEC_134 = 2;
[[vk::constant_id(1135)]] const uint BANJO_BOOL_SPEC_135 = 2;
[[vk::constant_id(1136)]] const uint BANJO_BOOL_SPEC_136 = 2;
[[vk::constant_id(1137)]] const uint BANJO_BOOL_SPEC_137 = 2;
[[vk::constant_id(1138)]] const uint BANJO_BOOL_SPEC_138 = 2;
[[vk::constant_id(1139)]] const uint BANJO_BOOL_SPEC_139 = 2;
[[vk::constant_id(1140)]] const uint BANJO_BOOL_SPEC_140 = 2;
[[vk::constant_id(1141)]] const uint BANJO_BOOL_SPEC_141 = 2;
[[vk::constant_id(1142)]] const uint BANJO_BOOL_SPEC_142 = 2;
[[vk::constant_id(1143)]] const uint BANJO_BOOL_SPEC_143 = 2;
[[vk::constant_id(1144)]] const uint BANJO_BOOL_SPEC_144 = 2;
[[vk::constant_id(1145)]] const uint BANJO_BOOL_SPEC_145 = 2;
[[vk::constant_id(1146)]] const uint BANJO_BOOL_SPEC_146 = 2;
[[vk::constant_id(1147)]] const uint BANJO_BOOL_SPEC_147 = 2;
[[vk::constant_id(1148)]] const uint BANJO_BOOL_SPEC_148 = 2;
[[vk::constant_id(1149)]] const uint BANJO_BOOL_SPEC_149 = 2;
[[vk::constant_id(1150)]] const uint BANJO_BOOL_SPEC_150 = 2;
[[vk::constant_id(1151)]] const uint BANJO_BOOL_SPEC_151 = 2;
[[vk::constant_id(1152)]] const uint BANJO_BOOL_SPEC_152 = 2;
[[vk::constant_id(1153)]] const uint BANJO_BOOL_SPEC_153 = 2;
[[vk::constant_id(1154)]] const uint BANJO_BOOL_SPEC_154 = 2;
[[vk::constant_id(1155)]] const uint BANJO_BOOL_SPEC_155 = 2;
[[vk::constant_id(1156)]] const uint BANJO_BOOL_SPEC_156 = 2;
[[vk::constant_id(1157)]] const uint BANJO_BOOL_SPEC_157 = 2;
[[vk::constant_id(1158)]] const uint BANJO_BOOL_SPEC_158 = 2;
[[vk::constant_id(1159)]] const uint BANJO_BOOL_SPEC_159 = 2;
[[vk::constant_id(1160)]] const uint BANJO_BOOL_SPEC_160 = 2;
[[vk::constant_id(1161)]] const uint BANJO_BOOL_SPEC_161 = 2;
[[vk::constant_id(1162)]] const uint BANJO_BOOL_SPEC_162 = 2;
[[vk::constant_id(1163)]] const uint BANJO_BOOL_SPEC_163 = 2;
[[vk::constant_id(1164)]] const uint BANJO_BOOL_SPEC_164 = 2;
[[vk::constant_id(1165)]] const uint BANJO_BOOL_SPEC_165 = 2;
[[vk::constant_id(1166)]] const uint BANJO_BOOL_SPEC_166 = 2;
[[vk::constant_id(1167)]] const uint BANJO_BOOL_SPEC_167 = 2;
[[vk::constant_id(1168)]] const uint BANJO_BOOL_SPEC_168 = 2;
[[vk::constant_id(1169)]] const uint BANJO_BOOL_SPEC_169 = 2;
[[vk::constant_id(1170)]] const uint BANJO_BOOL_SPEC_170 = 2;
[[vk::constant_id(1171)]] const uint BANJO_BOOL_SPEC_171 = 2;
[[vk::constant_id(1172)]] const uint BANJO_BOOL_SPEC_172 = 2;
[[vk::constant_id(1173)]] const uint BANJO_BOOL_SPEC_173 = 2;
[[vk::constant_id(1174)]] const uint BANJO_BOOL_SPEC_174 = 2;
[[vk::constant_id(1175)]] const uint BANJO_BOOL_SPEC_175 = 2;
[[vk::constant_id(1176)]] const uint BANJO_BOOL_SPEC_176 = 2;
[[vk::constant_id(1177)]] const uint BANJO_BOOL_SPEC_177 = 2;
[[vk::constant_id(1178)]] const uint BANJO_BOOL_SPEC_178 = 2;
[[vk::constant_id(1179)]] const uint BANJO_BOOL_SPEC_179 = 2;
[[vk::constant_id(1180)]] const uint BANJO_BOOL_SPEC_180 = 2;
[[vk::constant_id(1181)]] const uint BANJO_BOOL_SPEC_181 = 2;
[[vk::constant_id(1182)]] const uint BANJO_BOOL_SPEC_182 = 2;
[[vk::constant_id(1183)]] const uint BANJO_BOOL_SPEC_183 = 2;
[[vk::constant_id(1184)]] const uint BANJO_BOOL_SPEC_184 = 2;
[[vk::constant_id(1185)]] const uint BANJO_BOOL_SPEC_185 = 2;
[[vk::constant_id(1186)]] const uint BANJO_BOOL_SPEC_186 = 2;
[[vk::constant_id(1187)]] const uint BANJO_BOOL_SPEC_187 = 2;
[[vk::constant_id(1188)]] const uint BANJO_BOOL_SPEC_188 = 2;
[[vk::constant_id(1189)]] const uint BANJO_BOOL_SPEC_189 = 2;
[[vk::constant_id(1190)]] const uint BANJO_BOOL_SPEC_190 = 2;
[[vk::constant_id(1191)]] const uint BANJO_BOOL_SPEC_191 = 2;
[[vk::constant_id(1192)]] const uint BANJO_BOOL_SPEC_192 = 2;
[[vk::constant_id(1193)]] const uint BANJO_BOOL_SPEC_193 = 2;
[[vk::constant_id(1194)]] const uint BANJO_BOOL_SPEC_194 = 2;
[[vk::constant_id(1195)]] const uint BANJO_BOOL_SPEC_195 = 2;
[[vk::constant_id(1196)]] const uint BANJO_BOOL_SPEC_196 = 2;
[[vk::constant_id(1197)]] const uint BANJO_BOOL_SPEC_197 = 2;
[[vk::constant_id(1198)]] const uint BANJO_BOOL_SPEC_198 = 2;
[[vk::constant_id(1199)]] const uint BANJO_BOOL_SPEC_199 = 2;
[[vk::constant_id(1200)]] const uint BANJO_BOOL_SPEC_200 = 2;
[[vk::constant_id(1201)]] const uint BANJO_BOOL_SPEC_201 = 2;
[[vk::constant_id(1202)]] const uint BANJO_BOOL_SPEC_202 = 2;
[[vk::constant_id(1203)]] const uint BANJO_BOOL_SPEC_203 = 2;
[[vk::constant_id(1204)]] const uint BANJO_BOOL_SPEC_204 = 2;
[[vk::constant_id(1205)]] const uint BANJO_BOOL_SPEC_205 = 2;
[[vk::constant_id(1206)]] const uint BANJO_BOOL_SPEC_206 = 2;
[[vk::constant_id(1207)]] const uint BANJO_BOOL_SPEC_207 = 2;
[[vk::constant_id(1208)]] const uint BANJO_BOOL_SPEC_208 = 2;
[[vk::constant_id(1209)]] const uint BANJO_BOOL_SPEC_209 = 2;
[[vk::constant_id(1210)]] const uint BANJO_BOOL_SPEC_210 = 2;
[[vk::constant_id(1211)]] const uint BANJO_BOOL_SPEC_211 = 2;
[[vk::constant_id(1212)]] const uint BANJO_BOOL_SPEC_212 = 2;
[[vk::constant_id(1213)]] const uint BANJO_BOOL_SPEC_213 = 2;
[[vk::constant_id(1214)]] const uint BANJO_BOOL_SPEC_214 = 2;
[[vk::constant_id(1215)]] const uint BANJO_BOOL_SPEC_215 = 2;
[[vk::constant_id(1216)]] const uint BANJO_BOOL_SPEC_216 = 2;
[[vk::constant_id(1217)]] const uint BANJO_BOOL_SPEC_217 = 2;
[[vk::constant_id(1218)]] const uint BANJO_BOOL_SPEC_218 = 2;
[[vk::constant_id(1219)]] const uint BANJO_BOOL_SPEC_219 = 2;
[[vk::constant_id(1220)]] const uint BANJO_BOOL_SPEC_220 = 2;
[[vk::constant_id(1221)]] const uint BANJO_BOOL_SPEC_221 = 2;
[[vk::constant_id(1222)]] const uint BANJO_BOOL_SPEC_222 = 2;
[[vk::constant_id(1223)]] const uint BANJO_BOOL_SPEC_223 = 2;
[[vk::constant_id(1224)]] const uint BANJO_BOOL_SPEC_224 = 2;
[[vk::constant_id(1225)]] const uint BANJO_BOOL_SPEC_225 = 2;
[[vk::constant_id(1226)]] const uint BANJO_BOOL_SPEC_226 = 2;
[[vk::constant_id(1227)]] const uint BANJO_BOOL_SPEC_227 = 2;
[[vk::constant_id(1228)]] const uint BANJO_BOOL_SPEC_228 = 2;
[[vk::constant_id(1229)]] const uint BANJO_BOOL_SPEC_229 = 2;
[[vk::constant_id(1230)]] const uint BANJO_BOOL_SPEC_230 = 2;
[[vk::constant_id(1231)]] const uint BANJO_BOOL_SPEC_231 = 2;
[[vk::constant_id(1232)]] const uint BANJO_BOOL_SPEC_232 = 2;
[[vk::constant_id(1233)]] const uint BANJO_BOOL_SPEC_233 = 2;
[[vk::constant_id(1234)]] const uint BANJO_BOOL_SPEC_234 = 2;
[[vk::constant_id(1235)]] const uint BANJO_BOOL_SPEC_235 = 2;
[[vk::constant_id(1236)]] const uint BANJO_BOOL_SPEC_236 = 2;
[[vk::constant_id(1237)]] const uint BANJO_BOOL_SPEC_237 = 2;
[[vk::constant_id(1238)]] const uint BANJO_BOOL_SPEC_238 = 2;
[[vk::constant_id(1239)]] const uint BANJO_BOOL_SPEC_239 = 2;
[[vk::constant_id(1240)]] const uint BANJO_BOOL_SPEC_240 = 2;
[[vk::constant_id(1241)]] const uint BANJO_BOOL_SPEC_241 = 2;
[[vk::constant_id(1242)]] const uint BANJO_BOOL_SPEC_242 = 2;
[[vk::constant_id(1243)]] const uint BANJO_BOOL_SPEC_243 = 2;
[[vk::constant_id(1244)]] const uint BANJO_BOOL_SPEC_244 = 2;
[[vk::constant_id(1245)]] const uint BANJO_BOOL_SPEC_245 = 2;
[[vk::constant_id(1246)]] const uint BANJO_BOOL_SPEC_246 = 2;
[[vk::constant_id(1247)]] const uint BANJO_BOOL_SPEC_247 = 2;
[[vk::constant_id(1248)]] const uint BANJO_BOOL_SPEC_248 = 2;
[[vk::constant_id(1249)]] const uint BANJO_BOOL_SPEC_249 = 2;
[[vk::constant_id(1250)]] const uint BANJO_BOOL_SPEC_250 = 2;
[[vk::constant_id(1251)]] const uint BANJO_BOOL_SPEC_251 = 2;
[[vk::constant_id(1252)]] const uint BANJO_BOOL_SPEC_252 = 2;
[[vk::constant_id(1253)]] const uint BANJO_BOOL_SPEC_253 = 2;
[[vk::constant_id(1254)]] const uint BANJO_BOOL_SPEC_254 = 2;
[[vk::constant_id(1255)]] const uint BANJO_BOOL_SPEC_255 = 2;
#define BANJO_BOOL(A)              ((BANJO_BOOL_SPEC_##A != 2u) ? BANJO_BOOL_SPEC_##A : BANJO_BOOL_RT(A))
#define g_SwappedTexcoords         (MASSEFFECT_UBO ? MASSEFFECT_SHARED_UINT(260) : vk::RawBufferLoad<uint>(g_PushConstants.SharedConstants + 260))
#define g_HalfPixelOffset          (MASSEFFECT_UBO ? float2(MASSEFFECT_SHARED_FLOAT(264), MASSEFFECT_SHARED_FLOAT(268)) : vk::RawBufferLoad<float2>(g_PushConstants.SharedConstants + 264))
#define g_AlphaThreshold           (MASSEFFECT_UBO ? MASSEFFECT_SHARED_FLOAT(272) : vk::RawBufferLoad<float>(g_PushConstants.SharedConstants + 272))
#define g_AlphaFunction            (MASSEFFECT_UBO ? MASSEFFECT_SHARED_UINT(276) : vk::RawBufferLoad<uint>(g_PushConstants.SharedConstants + 276))
#define g_NdcScale                 (MASSEFFECT_UBO ? float2(MASSEFFECT_SHARED_FLOAT(280), MASSEFFECT_SHARED_FLOAT(284)) : vk::RawBufferLoad<float2>(g_PushConstants.SharedConstants + 280))
#define g_NdcOffset                (MASSEFFECT_UBO ? float2(MASSEFFECT_SHARED_FLOAT(288), MASSEFFECT_SHARED_FLOAT(292)) : vk::RawBufferLoad<float2>(g_PushConstants.SharedConstants + 288))
#define g_InputRemap(LOC)          (MASSEFFECT_UBO ? MASSEFFECT_SHARED_UINT(296 + (LOC) * 4) : vk::RawBufferLoad<uint>(g_PushConstants.SharedConstants + 296 + (LOC) * 4))
#define g_VertexIndexBase          (MASSEFFECT_UBO ? MASSEFFECT_SHARED_UINT(544) : vk::RawBufferLoad<uint>(g_PushConstants.SharedConstants + 544))

[[vk::constant_id(0)]] const uint g_SpecConstants = 0;
[[vk::constant_id(2)]] const uint g_SpecConstants2 = 0;
#define BANJO_FLT_LO select((g_SpecConstants2 & SPEC2_CLAMP_IMMEDIATE) != 0, FLT_MIN, MASSEFFECT_SHARED_FLOAT(784))
#define BANJO_FLT_HI select((g_SpecConstants2 & SPEC2_CLAMP_IMMEDIATE) != 0, FLT_MAX, MASSEFFECT_SHARED_FLOAT(788))
#define BANJO_OUTPUTS_WRITE_ZERO ((g_SpecConstants2 & SPEC2_OUTPUTS_WRITE_ZERO) != 0)
#define BANJO_LIT_C(V, BIT, M, X) select(and(((M) & (BIT)) != 0u, (g_SpecConstants2 & SPEC2_LITERALS_IMMEDIATE) == 0u), (V), asfloat(X##u))
#define BANJO_LITERAL_PS(N, X, Y, Z, W, M) float4(BANJO_LIT_C(g_UboPixel.v[N].x, 1u, M, X), \
    BANJO_LIT_C(g_UboPixel.v[N].y, 2u, M, Y), BANJO_LIT_C(g_UboPixel.v[N].z, 4u, M, Z), BANJO_LIT_C(g_UboPixel.v[N].w, 8u, M, W))
#define BANJO_LITERAL_VS(N, X, Y, Z, W, M) float4(BANJO_LIT_C(g_UboVertex.v[N].x, 1u, M, X), \
    BANJO_LIT_C(g_UboVertex.v[N].y, 2u, M, Y), BANJO_LIT_C(g_UboVertex.v[N].z, 4u, M, Z), BANJO_LIT_C(g_UboVertex.v[N].w, 8u, M, W))

#define g_SpecConstants() g_SpecConstants

[[vk::constant_id(61)]] const uint g_SignSlots = 0xFFFFFFFF;
#define BANJO_SLOT_SIGNS(REG) ((g_SignSlots & (1u << (REG))) != 0)
[[vk::constant_id(60)]] const uint g_PsInputs = 0xFFFFFFFF;
#define BANJO_PS_READS(L) ((g_PsInputs & (1u << (L))) != 0)

uint banjoVfetchWord(uint K, int dword)
{
    const uint2 address = MASSEFFECT_UBO ? uint2(MASSEFFECT_SHARED_UINT(520 + K * 8), MASSEFFECT_SHARED_UINT(524 + K * 8))
                                         : vk::RawBufferLoad<uint2>(g_PushConstants.SharedConstants + 520 + K * 8, 8);
    const uint words = MASSEFFECT_UBO ? MASSEFFECT_SHARED_UINT(536 + K * 4)
                                      : vk::RawBufferLoad<uint>(g_PushConstants.SharedConstants + 536 + K * 4);
    if (dword < 0 || uint(dword) >= words)
        return 0;
    return vk::RawBufferLoad<uint>(((uint64_t(address.y) << 32) | uint64_t(address.x)) + uint64_t(uint(dword)) * 4, 4);
}

float4 banjoVfetchPacked(uint4 values, uint4 widths, uint isSigned, uint isInteger)
{
    float4 result;
    [unroll] for (uint i = 0; i < 4; i++)
    {
        const uint width = widths[i];
        if (width == 0)
        {
            result[i] = i == 3 ? 1.0 : 0.0;
            continue;
        }
        const uint value = values[i] & ((1u << width) - 1u);
        if (isSigned != 0)
        {
            const int signedValue = int(value << (32 - width)) >> (32 - width);
            result[i] = isInteger != 0 ? float(signedValue)
                                       : max(float(signedValue) / float((1u << (width - 1)) - 1u), -1.0);
        }
        else
        {
            result[i] = isInteger != 0 ? float(value) : float(value) / float((1u << width) - 1u);
        }
    }
    return result;
}

uint banjoVfetchCount(uint format)
{
    switch (format)
    {
    case 26: case 32: case 34: case 37: return 2;
    case 35: case 57: return 3;
    case 38: return 4;
    default: return 1;
    }
}

uint4 banjoVfetchWords(uint K, int dword, uint n)
{
    [branch] if ((g_SpecConstants() & SPEC_CONSTANT_VFETCH_WORDWISE) == 0 && (g_SpecConstants2 & SPEC2_BONES_SELECT) == 0)
    {
        const uint2 address = uint2(MASSEFFECT_SHARED_UINT(520 + K * 8), MASSEFFECT_SHARED_UINT(524 + K * 8));
        const uint words = MASSEFFECT_SHARED_UINT(536 + K * 4);
        uint4 w = uint4(0, 0, 0, 0);
        const uint64_t base = (uint64_t(address.y) << 32) | uint64_t(address.x);
        [unroll] for (uint i = 0; i < 4; i++)
        {
            if (i < n)
                w[i] = vk::RawBufferLoad<uint>(base + uint64_t(min(uint(dword + int(i)), words) * 4u), 4);
        }
        return w;
    }
    [branch] if ((g_SpecConstants() & SPEC_CONSTANT_VFETCH_WORDWISE) == 0)
    {
        const uint2 address = MASSEFFECT_UBO ? uint2(MASSEFFECT_SHARED_UINT(520 + K * 8), MASSEFFECT_SHARED_UINT(524 + K * 8))
                                             : vk::RawBufferLoad<uint2>(g_PushConstants.SharedConstants + 520 + K * 8, 8);
        const uint words = MASSEFFECT_UBO ? MASSEFFECT_SHARED_UINT(536 + K * 4)
                                          : vk::RawBufferLoad<uint>(g_PushConstants.SharedConstants + 536 + K * 4);
        uint4 w = uint4(0, 0, 0, 0);
        const uint64_t base = (uint64_t(address.y) << 32) | uint64_t(address.x);
        const uint last = max(words, 1u) - 1u;
        [unroll] for (uint i = 0; i < 4; i++)
        {
            if (i < n)
            {
                const uint index = uint(dword + int(i));
                const uint loaded = vk::RawBufferLoad<uint>(base + uint64_t(min(index, last) * 4u), 4);
                w[i] = select(index < words, loaded, 0u);
            }
        }
        return w;
    }
    uint4 w = uint4(banjoVfetchWord(K, dword), 0, 0, 0);
    if (n > 1) w.y = banjoVfetchWord(K, dword + 1);
    if (n > 2) w.z = banjoVfetchWord(K, dword + 2);
    if (n > 3) w.w = banjoVfetchWord(K, dword + 3);
    return w;
}

float4 banjoVfetch(uint K, int dword, uint format, uint isSigned, uint isInteger, int expAdjust)
{
    float4 result = float4(0.0, 0.0, 0.0, 1.0);
    const uint4 words = banjoVfetchWords(K, dword, banjoVfetchCount(format));
    const uint w0 = words.x;
    switch (format)
    {
    case 6:
        result = banjoVfetchPacked(uint4(w0, w0 >> 8, w0 >> 16, w0 >> 24), uint4(8, 8, 8, 8), isSigned, isInteger);
        break;
    case 7:
        result = banjoVfetchPacked(uint4(w0, w0 >> 10, w0 >> 20, w0 >> 30), uint4(10, 10, 10, 2), isSigned, isInteger);
        break;
    case 16:
        result = banjoVfetchPacked(uint4(w0, w0 >> 11, w0 >> 22, 0), uint4(11, 11, 10, 0), isSigned, isInteger);
        break;
    case 17:
        result = banjoVfetchPacked(uint4(w0, w0 >> 10, w0 >> 21, 0), uint4(10, 11, 11, 0), isSigned, isInteger);
        break;
    case 25:
        result = banjoVfetchPacked(uint4(w0, w0 >> 16, 0, 0), uint4(16, 16, 0, 0), isSigned, isInteger);
        break;
    case 26:
    {
        const uint w1 = words.y;
        result = banjoVfetchPacked(uint4(w0, w0 >> 16, w1, w1 >> 16), uint4(16, 16, 16, 16), isSigned, isInteger);
        break;
    }
    case 31:
        result.xy = f16tof32(uint2(w0, w0 >> 16));
        return result;
    case 32:
    {
        const uint w1 = words.y;
        result = f16tof32(uint4(w0, w0 >> 16, w1, w1 >> 16));
        return result;
    }
    case 33:
    case 34:
    case 35:
    {
        const uint count = format - 32;
        [unroll] for (uint i = 0; i < 4; i++)
        {
            if (i >= count)
                break;
            const uint w = words[i];
            float value = isSigned != 0 ? float(int(w)) : float(w);
            if (isInteger == 0)
                value = isSigned != 0 ? max(value / 2147483647.0, -1.0) : value / 4294967295.0;
            result[i] = value;
        }
        break;
    }
    case 36:
        return float4(asfloat(w0), 0.0, 0.0, 1.0);
    case 37:
        return float4(asfloat(w0), asfloat(words.y), 0.0, 1.0);
    case 57:
        return float4(asfloat(w0), asfloat(words.y), asfloat(words.z), 1.0);
    case 38:
        return asfloat(words);
    default:
        break;
    }
    return expAdjust != 0 ? result * exp2(float(expAdjust)) : result;
}

float4 banjoVfetchAligned4(uint K, int dword)
{
    [branch] if ((g_SpecConstants() & SPEC_CONSTANT_VFETCH_WORDWISE) == 0 && (g_SpecConstants2 & SPEC2_BONES_SELECT) == 0)
    {
        const uint2 address = uint2(MASSEFFECT_SHARED_UINT(520 + K * 8), MASSEFFECT_SHARED_UINT(524 + K * 8));
        const uint words = MASSEFFECT_SHARED_UINT(536 + K * 4);
        const uint64_t base = (uint64_t(address.y) << 32) | uint64_t(address.x);
        const uint limit = (words + 3u) & ~3u;
        return asfloat(vk::RawBufferLoad<uint4>(base + uint64_t(min(uint(dword), limit) * 4u), 16));
    }
    [branch] if ((g_SpecConstants() & SPEC_CONSTANT_VFETCH_WORDWISE) == 0)
    {
        const uint2 address = MASSEFFECT_UBO ? uint2(MASSEFFECT_SHARED_UINT(520 + K * 8), MASSEFFECT_SHARED_UINT(524 + K * 8))
                                             : vk::RawBufferLoad<uint2>(g_PushConstants.SharedConstants + 520 + K * 8, 8);
        const uint words = MASSEFFECT_UBO ? MASSEFFECT_SHARED_UINT(536 + K * 4)
                                          : vk::RawBufferLoad<uint>(g_PushConstants.SharedConstants + 536 + K * 4);
        const uint64_t base = (uint64_t(address.y) << 32) | uint64_t(address.x);
        const uint index = uint(dword);
        const uint last = (max(words, 1u) - 1u) & ~3u;
        const uint4 loaded = vk::RawBufferLoad<uint4>(base + uint64_t(min(index, last) * 4u), 16);
        return asfloat(select(uint4(index, index + 1u, index + 2u, index + 3u) < words, loaded, 0u));
    }
    return banjoVfetch(K, dword, 38, 0, 0, 0);
}

uint banjoMemexportSwap(uint v, uint endian)
{
    if (endian == 1u || endian == 2u)
        v = ((v & 0x00FF00FFu) << 8) | ((v >> 8) & 0x00FF00FFu);
    if (endian == 2u || endian == 3u)
        v = (v << 16) | (v >> 16);
    return v;
}

uint banjoMemexportPack(float4 v, uint4 widths, uint isSigned, uint isInteger)
{
    uint packed = 0u;
    uint shift = 0u;
    [unroll] for (uint i = 0; i < 4; i++)
    {
        const uint width = widths[i];
        if (width == 0u)
            continue;
        const float x = isnan(v[i]) ? 0.0 : v[i];
        uint bits;
        if (isSigned != 0u)
        {
            const float maxValue = float((1u << (width - 1u)) - 1u);
            const float scaled = isInteger != 0u ? clamp(x, -1.0 - maxValue, maxValue) : clamp(x, -1.0, 1.0) * maxValue;
            bits = uint(int(round(scaled))) & ((1u << width) - 1u);
        }
        else
        {
            const float maxValue = float((1u << width) - 1u);
            bits = uint(round(isInteger != 0u ? clamp(x, 0.0, maxValue) : saturate(x) * maxValue));
        }
        packed |= bits << shift;
        shift += width;
    }
    return packed;
}

#define g_TessLevel     (MASSEFFECT_UBO ? MASSEFFECT_SHARED_UINT(720) : vk::RawBufferLoad<uint>(g_PushConstants.SharedConstants + 720))
#define g_TessPatchBase (MASSEFFECT_UBO ? MASSEFFECT_SHARED_UINT(724) : vk::RawBufferLoad<uint>(g_PushConstants.SharedConstants + 724))
#define g_TessPatchMin  (MASSEFFECT_UBO ? MASSEFFECT_SHARED_UINT(728) : vk::RawBufferLoad<uint>(g_PushConstants.SharedConstants + 728))
#define g_TessPatchMax  (MASSEFFECT_UBO ? MASSEFFECT_SHARED_UINT(732) : vk::RawBufferLoad<uint>(g_PushConstants.SharedConstants + 732))

void banjoTessDomain(uint id, inout float4 r0, inout float4 r1)
{
    const uint word = g_TessLevel;
    const uint n = word & 0xFFFFu;
    uint patch, a, b;
    [branch] if ((word & 0x40000000u) != 0u)
    {
        const uint points = (n + 1u) * (n + 2u) / 2u;
        patch = id / points;
        const uint local = id - patch * points;
        uint row = uint((sqrt(8.0 * float(local) + 1.0) - 1.0) * 0.5);
        if ((row + 1u) * (row + 2u) / 2u <= local)
            row++;
        if (row * (row + 1u) / 2u > local)
            row--;
        a = row;
        b = local - row * (row + 1u) / 2u;
    }
    else
    {
    const uint perPatch = 3u * n * n;
    patch = id / perPatch;
    const uint local = id - patch * perPatch;
    const uint t = local / 3u;
    uint corner = local - t * 3u;
    if ((word >> 31) != 0u && corner != 0u)
        corner = 3u - corner;
    uint row = uint(sqrt(float(t)));
    if ((row + 1u) * (row + 1u) <= t)
        row++;
    if (row * row > t)
        row--;
    const uint j = t - row * row;
    const uint k = j >> 1;
    a = row;
    b = k;
    if ((j & 1u) == 0u)
    {
        if (corner == 1u) { a = row + 1u; b = k; }
        else if (corner == 2u) { a = row + 1u; b = k + 1u; }
    }
    else
    {
        if (corner == 1u) { a = row + 1u; b = k + 1u; }
        else if (corner == 2u) { a = row; b = k + 1u; }
    }
    }
    const float inv = 1.0 / float(n);
    const float3 domain = float3(1.0 - float(a) * inv, float(a - b) * inv, float(b) * inv);
    r0 = float4(domain.z, domain.y, domain.x, 0.0);
    r1 = float4(float(clamp(patch + g_TessPatchBase, g_TessPatchMin, g_TessPatchMax)), 0.0, 0.0, 0.0);
}

void banjoMemexportStore(float4 eA, float4 e0, float4 e1, float4 e2, float4 e3, float4 e4, uint written)
{
    if (written == 0u)
        return;
    const uint4 a = asuint(eA);
    if ((a.x >> 30) != 1u || (a.y >> 23) != 0x96u || (a.z >> 23) != 0x96u || (a.w >> 23) != 0x96u)
        return;
    const uint base = (a.x & 0x3FFFFFFFu) << 2;
    uint64_t device = 0;
    uint limit = 0u;
    [unroll] for (uint s = 0; s < 4; s++)
    {
        const uint4 stream = MASSEFFECT_UBO
            ? uint4(MASSEFFECT_SHARED_UINT(656 + s * 16), MASSEFFECT_SHARED_UINT(660 + s * 16),
                    MASSEFFECT_SHARED_UINT(664 + s * 16), MASSEFFECT_SHARED_UINT(668 + s * 16))
            : vk::RawBufferLoad<uint4>(g_PushConstants.SharedConstants + 656 + s * 16, 16);
        if (stream.y != 0u && stream.x == base)
        {
            device = (uint64_t(stream.w) << 32) | uint64_t(stream.z);
            limit = stream.y;
        }
    }
    if (device == 0)
        return;
    const uint index = a.y & 0x7FFFFFu;
    const uint count = a.w & 0x7FFFFFu;
    const uint format = (a.z >> 8) & 0x3Fu;
    const uint isSigned = (a.z >> 16) & 1u;
    const uint isInteger = (a.z >> 17) & 1u;
    const uint endian = a.z & 7u;
    const bool swapRB = ((a.z >> 19) & 1u) != 0u;
    float4 elements[5] = {e0, e1, e2, e3, e4};
    [unroll] for (uint k = 0; k < 5; k++)
    {
        if (((written >> k) & 1u) == 0u || index + k >= count)
            continue;
        const float4 v = swapRB ? elements[k].zyxw : elements[k];
        uint4 words = uint4(0u, 0u, 0u, 0u);
        uint n = 0u;
        switch (format)
        {
        case 6u:
        case 50u:
            words.x = banjoMemexportPack(v, uint4(8, 8, 8, 8), isSigned, isInteger);
            n = 1u;
            break;
        case 7u:
        case 54u:
            words.x = banjoMemexportPack(v, uint4(10, 10, 10, 2), isSigned, isInteger);
            n = 1u;
            break;
        case 25u:
            words.x = banjoMemexportPack(v, uint4(16, 16, 0, 0), isSigned, isInteger);
            n = 1u;
            break;
        case 26u:
            words.x = banjoMemexportPack(v, uint4(16, 16, 0, 0), isSigned, isInteger);
            words.y = banjoMemexportPack(v.zwxy, uint4(16, 16, 0, 0), isSigned, isInteger);
            n = 2u;
            break;
        case 31u:
            words.x = f32tof16(v.x) | (f32tof16(v.y) << 16);
            n = 1u;
            break;
        case 32u:
            words.x = f32tof16(v.x) | (f32tof16(v.y) << 16);
            words.y = f32tof16(v.z) | (f32tof16(v.w) << 16);
            n = 2u;
            break;
        case 36u:
            words.x = asuint(v.x);
            n = 1u;
            break;
        case 37u:
            words.xy = asuint(v.xy);
            n = 2u;
            break;
        case 38u:
            words = asuint(v);
            n = 4u;
            break;
        default:
            return;
        }
        const uint offset = (index + k) * n * 4u;
        if (offset + n * 4u > limit)
            continue;
        [unroll] for (uint i = 0; i < 4; i++)
        {
            if (i < n)
                vk::RawBufferStore<uint>(device + offset + i * 4u, words[i]);
        }
    }
}

#else

#define DEFINE_SHARED_CONSTANTS() \
    uint g_Booleans : packoffset(c16.x); \
    uint g_SwappedTexcoords : packoffset(c16.y); \
    float2 g_HalfPixelOffset : packoffset(c16.z); \
    float g_AlphaThreshold : packoffset(c17.x); \
    uint g_AlphaFunction : packoffset(c17.y); \
    float2 g_NdcScale : packoffset(c17.z); \
    float2 g_NdcOffset : packoffset(c18.x);

uint g_SpecConstants();
static const uint g_SpecConstants2 = 0;
#define BANJO_FLT_LO FLT_MIN
#define BANJO_FLT_HI FLT_MAX
#define BANJO_OUTPUTS_WRITE_ZERO false
#define BANJO_LITERAL_PS(N, X, Y, Z, W, M) asfloat(uint4(X, Y, Z, W))
#define BANJO_LITERAL_VS(N, X, Y, Z, W, M) asfloat(uint4(X, Y, Z, W))
#define BANJO_SLOT_SIGNS(REG) true
#define BANJO_PS_READS(L) true

#define g_InputRemap(LOC) 0xFFF
#define BANJO_BOOL(A) 0
#define g_VertexIndexBase 0u
float4 banjoVfetch(uint K, int dword, uint format, uint isSigned, uint isInteger, int expAdjust) { return float4(0.0, 0.0, 0.0, 1.0); }
float4 banjoVfetchAligned4(uint K, int dword) { return float4(0.0, 0.0, 0.0, 0.0); }
void banjoMemexportStore(float4 eA, float4 e0, float4 e1, float4 e2, float4 e3, float4 e4, uint written) {}
#define g_TessLevel 0u
void banjoTessDomain(uint id, inout float4 r0, inout float4 r1) {}

#endif


#define BANJO_SHORT_CIRCUIT ((g_SpecConstants() & SPEC_CONSTANT_SHORT_CIRCUIT) != 0)
#define banjoSel(C, A, B) (BANJO_SHORT_CIRCUIT ? ((C) ? (A) : (B)) : select((C), (A), (B)))
#define banjoAnd(A, B) (BANJO_SHORT_CIRCUIT ? ((A) && (B)) : and((A), (B)))
#define banjoOr(A, B) (BANJO_SHORT_CIRCUIT ? ((A) || (B)) : or((A), (B)))
float banjoSel0(bool c, float v) { return BANJO_SHORT_CIRCUIT ? (c ? 0.0 : v) : select(c, 0.0, v); }
float2 banjoSel0(bool c, float2 v)
{
    [branch] if (BANJO_SHORT_CIRCUIT) return c ? 0.0 : v;
    return select(bool2(c, c), float2(0.0, 0.0), v);
}
float3 banjoSel0(bool c, float3 v)
{
    [branch] if (BANJO_SHORT_CIRCUIT) return c ? 0.0 : v;
    return select(bool3(c, c, c), float3(0.0, 0.0, 0.0), v);
}
float4 banjoSel0(bool c, float4 v)
{
    [branch] if (BANJO_SHORT_CIRCUIT) return c ? 0.0 : v;
    return select(bool4(c, c, c, c), float4(0.0, 0.0, 0.0, 0.0), v);
}

float banjoMovaW(float v) { return v; }
float banjoMovaW(float2 v) { return v.y; }
float banjoMovaW(float3 v) { return v.z; }
float banjoMovaW(float4 v) { return v.w; }
Texture2D<float4> g_Texture2DDescriptorHeap[] : register(t0, space0);
Texture3D<float4> g_Texture3DDescriptorHeap[] : register(t0, space1);
TextureCube<float4> g_TextureCubeDescriptorHeap[] : register(t0, space2);
SamplerState g_SamplerDescriptorHeap[] : register(s0, space3);

uint2 getTexture2DDimensions(Texture2D<float4> texture)
{
    uint2 dimensions;
    texture.GetDimensions(dimensions.x, dimensions.y);
    return dimensions;
}

float4 masseffectGammaToLinear(float4 gamma)
{
    gamma = saturate(gamma);
    const bool4 high = gamma >= 96.0 / 255.0;
    const bool4 top = gamma >= 192.0 / 255.0;
    const bool4 mid = gamma >= 64.0 / 255.0;
    const float4 scale = select(high, select(top, 8.0 / 1024.0, 4.0 / 1024.0), select(mid, 2.0 / 1024.0, 1.0 / 1024.0));
    const float4 offset = select(high, select(top, -1024.0, -256.0), select(mid, -64.0, 0.0));
    float4 linearValue = gamma * ((255.0 * 1024.0) * scale) + offset;
    linearValue += trunc(linearValue * scale);
    return linearValue * (1.0 / 1023.0);
}

#define s0_Signs BANJO_SLOT_SIGNS(0)
#define s1_Signs BANJO_SLOT_SIGNS(1)
#define s2_Signs BANJO_SLOT_SIGNS(2)
#define s3_Signs BANJO_SLOT_SIGNS(3)
#define s4_Signs BANJO_SLOT_SIGNS(4)
#define s5_Signs BANJO_SLOT_SIGNS(5)
#define s6_Signs BANJO_SLOT_SIGNS(6)
#define s7_Signs BANJO_SLOT_SIGNS(7)
#define s8_Signs BANJO_SLOT_SIGNS(8)
#define s9_Signs BANJO_SLOT_SIGNS(9)
#define s10_Signs BANJO_SLOT_SIGNS(10)
#define s11_Signs BANJO_SLOT_SIGNS(11)
#define s12_Signs BANJO_SLOT_SIGNS(12)
#define s13_Signs BANJO_SLOT_SIGNS(13)
#define s14_Signs BANJO_SLOT_SIGNS(14)
#define s15_Signs BANJO_SLOT_SIGNS(15)
#define s16_Signs BANJO_SLOT_SIGNS(16)
#define s17_Signs BANJO_SLOT_SIGNS(17)
#define s18_Signs BANJO_SLOT_SIGNS(18)
#define s19_Signs BANJO_SLOT_SIGNS(19)
#define s20_Signs BANJO_SLOT_SIGNS(20)
#define s21_Signs BANJO_SLOT_SIGNS(21)
#define s22_Signs BANJO_SLOT_SIGNS(22)
#define s23_Signs BANJO_SLOT_SIGNS(23)
#define s24_Signs BANJO_SLOT_SIGNS(24)
#define s25_Signs BANJO_SLOT_SIGNS(25)
#define s26_Signs BANJO_SLOT_SIGNS(26)
#define s27_Signs BANJO_SLOT_SIGNS(27)
#define s28_Signs BANJO_SLOT_SIGNS(28)
#define s29_Signs BANJO_SLOT_SIGNS(29)
#define s30_Signs BANJO_SLOT_SIGNS(30)
#define s31_Signs BANJO_SLOT_SIGNS(31)

uint banjoIndexWithoutSigns(uint index, bool slotSigns)
{
    [branch] if ((g_SpecConstants2 & SPEC2_SIGN_MASK_ALWAYS) == 0 &&
                 (!slotSigns || (g_SpecConstants() & SPEC_CONSTANT_NO_TEXTURE_SIGNS) != 0))
        return index;
    return index & 0x00FFFFFF;
}

float4 masseffectApplyTextureSigns(float4 value, uint packedSigns)
{
    [branch] if (g_SpecConstants() & SPEC_CONSTANT_NO_TEXTURE_SIGNS)
        return value;
    [branch] if (packedSigns == 0)
        return value;
    const uint4 sign = (uint4(packedSigns, packedSigns, packedSigns, packedSigns) >> uint4(0, 2, 4, 6)) & 3;
    return select(sign == 2, value * 2.0 - 1.0, select(sign == 3, masseffectGammaToLinear(value), value));
}

float4 tfetch2D(uint resourceDescriptorIndex, uint samplerDescriptorIndex, float2 texCoord, float2 offset, float2 invSize,
               bool slotSigns = true)
{
    uint packedSigns = slotSigns ? resourceDescriptorIndex >> 24 : 0u;
    resourceDescriptorIndex = banjoIndexWithoutSigns(resourceDescriptorIndex, slotSigns);
    Texture2D<float4> texture = g_Texture2DDescriptorHeap[resourceDescriptorIndex];
    float2 displacement = offset * invSize;
    return masseffectApplyTextureSigns(
        texture.Sample(g_SamplerDescriptorHeap[samplerDescriptorIndex], texCoord + displacement), packedSigns);
}

float4 tfetch1D(uint resourceDescriptorIndex, uint samplerDescriptorIndex, float texCoord)
{
    Texture2D<float4> texture = g_Texture2DDescriptorHeap[resourceDescriptorIndex];
    return texture.Sample(g_SamplerDescriptorHeap[samplerDescriptorIndex], float2(texCoord, 0.5));
}

float2 getWeights2D(uint resourceDescriptorIndex, uint samplerDescriptorIndex, float2 texCoord, float2 offset)
{
    resourceDescriptorIndex = banjoIndexWithoutSigns(resourceDescriptorIndex, true);
    Texture2D<float4> texture = g_Texture2DDescriptorHeap[resourceDescriptorIndex];
    return select(isnan(texCoord), 0.0, frac(texCoord * getTexture2DDimensions(texture) + offset - 0.5));
}

float w0(float a)
{
    return (1.0f / 6.0f) * (a * (a * (-a + 3.0f) - 3.0f) + 1.0f);
}

float w1(float a)
{
    return (1.0f / 6.0f) * (a * a * (3.0f * a - 6.0f) + 4.0f);
}

float w2(float a)
{
    return (1.0f / 6.0f) * (a * (a * (-3.0f * a + 3.0f) + 3.0f) + 1.0f);
}

float w3(float a)
{
    return (1.0f / 6.0f) * (a * a * a);
}

float g0(float a)
{
    return w0(a) + w1(a);
}

float g1(float a)
{
    return w2(a) + w3(a);
}

float h0(float a)
{
    return -1.0f + w1(a) / (w0(a) + w1(a)) + 0.5f;
}

float h1(float a)
{
    return 1.0f + w3(a) / (w2(a) + w3(a)) + 0.5f;
}

float4 tfetch2DBicubic(uint resourceDescriptorIndex, uint samplerDescriptorIndex, float2 texCoord, float2 offset,
                       bool slotSigns = true)
{
    uint packedSigns = slotSigns ? resourceDescriptorIndex >> 24 : 0u;
    resourceDescriptorIndex = banjoIndexWithoutSigns(resourceDescriptorIndex, slotSigns);
    Texture2D<float4> texture = g_Texture2DDescriptorHeap[resourceDescriptorIndex];
    SamplerState samplerState = g_SamplerDescriptorHeap[samplerDescriptorIndex];
    uint2 dimensions = getTexture2DDimensions(texture);
    
    float x = texCoord.x * dimensions.x + offset.x;
    float y = texCoord.y * dimensions.y + offset.y;

    x -= 0.5f;
    y -= 0.5f;
    float px = floor(x);
    float py = floor(y);
    float fx = x - px;
    float fy = y - py;

    float g0x = g0(fx);
    float g1x = g1(fx);
    float h0x = h0(fx);
    float h1x = h1(fx);
    float h0y = h0(fy);
    float h1y = h1(fy);

    float4 r =
        g0(fy) * (g0x * texture.Sample(samplerState, float2(px + h0x, py + h0y) / float2(dimensions)) +
            g1x * texture.Sample(samplerState, float2(px + h1x, py + h0y) / float2(dimensions))) +
        g1(fy) * (g0x * texture.Sample(samplerState, float2(px + h0x, py + h1y) / float2(dimensions)) +
            g1x * texture.Sample(samplerState, float2(px + h1x, py + h1y) / float2(dimensions)));

    return masseffectApplyTextureSigns(r, packedSigns);
}

float4 tfetch3D(uint resourceDescriptorIndex, uint samplerDescriptorIndex, float3 texCoord, bool slotSigns = true)
{
    uint packedSigns = slotSigns ? resourceDescriptorIndex >> 24 : 0u;
    resourceDescriptorIndex = banjoIndexWithoutSigns(resourceDescriptorIndex, slotSigns);
    return masseffectApplyTextureSigns(
        g_Texture3DDescriptorHeap[resourceDescriptorIndex].Sample(g_SamplerDescriptorHeap[samplerDescriptorIndex], texCoord),
        packedSigns);
}

struct CubeMapData
{
    float3 cubeMapDirections[2];
    uint cubeMapIndex;
};

float4 tfetchCube(uint resourceDescriptorIndex, uint samplerDescriptorIndex, float3 texCoord, inout CubeMapData cubeMapData,
                  bool slotSigns = true)
{
    uint packedSigns = slotSigns ? resourceDescriptorIndex >> 24 : 0u;
    resourceDescriptorIndex = banjoIndexWithoutSigns(resourceDescriptorIndex, slotSigns);
    return masseffectApplyTextureSigns(
        g_TextureCubeDescriptorHeap[resourceDescriptorIndex].Sample(g_SamplerDescriptorHeap[samplerDescriptorIndex], cubeMapData.cubeMapDirections[texCoord.z]),
        packedSigns);
}

float4 tfetchR11G11B10(uint4 value)
{
    if (g_SpecConstants() & SPEC_CONSTANT_R11G11B10_NORMAL)
    {
        return float4(
            (value.x & 0x00000400 ? -1.0 : 0.0) + ((value.x & 0x3FF) / 1024.0),
            (value.x & 0x00200000 ? -1.0 : 0.0) + (((value.x >> 11) & 0x3FF) / 1024.0),
            (value.x & 0x80000000 ? -1.0 : 0.0) + (((value.x >> 22) & 0x1FF) / 512.0),
            0.0);
    }
    else
    {
        return asfloat(value);
    }
}

float4 tfetchTexcoord(uint swappedTexcoords, float4 value, uint semanticIndex)
{
    [branch] if (g_SpecConstants() & SPEC_CONSTANT_TEXCOORDS_UNSWAPPED)
        return value;
    return (swappedTexcoords & (1ull << semanticIndex)) != 0 ? value.yxwz : value;
}

float4 remapInput(float4 value, uint code)
{
    [branch] if (g_SpecConstants() & SPEC_CONSTANT_IDENTITY_REMAP)
        return value;
    [branch] if (code == 0xFFF)
        return value;

    const uint4 source = (uint4(code, code, code, code) >> uint4(0, 3, 6, 9)) & 7;
    float4 picked;
    [unroll] for (uint i = 0; i < 4; i++)
        picked[i] = value[min(source[i], 3u)];
    return select(source < 4, picked, select(source == 4, 0.0, select(source == 5, 1.0, value)));
}

float alphaTestValue(float alpha)
{
    bool pass = true;
    switch ((g_SpecConstants() & SPEC_CONSTANT_ALPHA_FUNC_MASK) >> SPEC_CONSTANT_ALPHA_FUNC_SHIFT)
    {
    case 0: pass = false; break;
    case 1: pass = alpha < g_AlphaThreshold; break;
    case 2: pass = alpha == g_AlphaThreshold; break;
    case 3: pass = alpha <= g_AlphaThreshold; break;
    case 4: pass = alpha > g_AlphaThreshold; break;
    case 5: pass = alpha != g_AlphaThreshold; break;
    case 6: pass = alpha >= g_AlphaThreshold; break;
    default: break;
    }
    return pass ? 1.0 : -1.0;
}

bool banjoAlphaFailsEarly(float alpha)
{
    const float t = g_AlphaThreshold;
    const float d = (abs(alpha) + abs(t)) * (1.0 / 4096.0) + 1.0e-30;
    switch ((g_SpecConstants() & SPEC_CONSTANT_ALPHA_FUNC_MASK) >> SPEC_CONSTANT_ALPHA_FUNC_SHIFT)
    {
    case 0: return true;
    case 1: return alpha - d >= t;
    case 2: return abs(alpha - t) > d;
    case 3: return alpha - d > t;
    case 4: return alpha + d <= t;
    case 6: return alpha + d < t;
    default: return false;
    }
}

void banjoEarlyAlphaQuad(bool fails)
{
    const float f = fails ? 1.0 : 0.0;
    const float dx = ddx_fine(f);
    const float pair = (f == 1.0 && dx == 0.0) ? 1.0 : 0.0;
    const float dy = ddy_fine(pair);
    if (pair == 1.0 && dy == 0.0) discard;
}

float4 cube(float4 value, inout CubeMapData cubeMapData)
{
    uint index = cubeMapData.cubeMapIndex;
    cubeMapData.cubeMapDirections[index] = value.xyz;
    ++cubeMapData.cubeMapIndex;
    
    return float4(0.0, 0.0, 0.0, index);
}

float4 dst(float4 src0, float4 src1)
{
    float4 dest;
    dest.x = 1.0;
    dest.y = src0.y * src1.y;
    dest.z = src0.z;
    dest.w = src1.w;
    return dest;
}

float4 max4(float4 src0)
{
    return max(max(src0.x, src0.y), max(src0.z, src0.w));
}

float2 getPixelCoord(uint resourceDescriptorIndex, float2 texCoord)
{
    resourceDescriptorIndex = banjoIndexWithoutSigns(resourceDescriptorIndex, true);
    return getTexture2DDimensions(g_Texture2DDescriptorHeap[resourceDescriptorIndex]) * texCoord;
}

float computeMipLevel(float2 pixelCoord)
{
    float2 dx = ddx(pixelCoord);
    float2 dy = ddy(pixelCoord);
    float deltaMaxSqr = max(dot(dx, dx), dot(dy, dy));
    return max(0.0, 0.5 * log2(deltaMaxSqr));
}

#endif

#endif
