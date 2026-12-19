#pragma once
// Experimental anatomical aliases. Duplicate anchor targets are allowed;
// the fitted actuator basis is deduplicated by physical bone index.
// Construct only from the deferred calibration worker, never during DLL loading.
inline std::map<std::string,std::string> const& DragonbornAliases(){
 static const std::map<std::string,std::string> aliases{
    {"jaw","jaw_m"},
    {"chin_l","chin_m_01"},
    {"chin_r","chin_m_01"},
    {"brow_m","nosebridge_m_03"},
    {"nose_under","nosetip_m_01"},
    {"brow_l_01","eyebrow_l_01"},
    {"brow_l_02","eyebrow_l_02"},
    {"brow_l_03","eyebrow_l_03"},
    {"brow_l_04","eyebrow_l_04"},
    {"nose_wing_l","nose_l_04"},
    {"nose_nasal_l_01","nose_l_02"},
    {"nose_nasal_l_02","nose_l_03"},
    {"cheek_upper_l","eyeorbit_l_05"},
    {"cheek_outer_l","cheek_l_01"},
    {"cheek_lower_l","cheek_l_03"},
    {"cheek_middle_l","cheek_l_02"},
    {"smilelines_l_01","sneer_l_01"},
    {"smilelines_l_02","sneer_l_02"},
    {"smilelines_l_03","mouthcorner_l"},
    {"smilelines_l_04","cheek_l_01"},
    {"brow_r_01","eyebrow_r_01"},
    {"brow_r_02","eyebrow_r_02"},
    {"brow_r_03","eyebrow_r_03"},
    {"brow_r_04","eyebrow_r_04"},
    {"nose_wing_r","nose_r_04"},
    {"nose_nasal_r_01","nose_r_02"},
    {"nose_nasal_r_02","nose_r_03"},
    {"cheek_upper_r","eyeorbit_r_05"},
    {"cheek_outer_r","cheek_r_01"},
    {"cheek_lower_r","cheek_r_03"},
    {"cheek_middle_r","cheek_r_02"},
    {"smilelines_r_01","sneer_r_01"},
    {"smilelines_r_02","sneer_r_02"},
    {"smilelines_r_03","mouthcorner_r"},
    {"smilelines_r_04","cheek_r_01"},
};
 return aliases;
}

// Includes the anatomical map and explicit solver contract. First-use only.
inline std::string const& DragonbornMappingIdentity(){
 static const std::string identity=[]{
  std::string value="dragonborn-skin-no-tongue-v1";
  for(auto const&[from,to]:DragonbornAliases())value+="|"+from+"="+to;
  return value;
 }();
 return identity;
}
