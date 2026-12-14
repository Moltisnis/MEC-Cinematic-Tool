#pragma once
#include <cmath>
#include <cstring>

// How the game's characters hold what they carry: the place of a weapon's bone 1 in RightHand, by its mesh's name (read
// from the game's own clips). Pure code, no game access. Turns are x y z w
namespace weapon_grip
{
  struct Place
  {
    float Move[3];                        // m
    float Turn[4];
  };

  struct Grip
  {
    char const* Mesh;                     // its mesh's name starts so
    float Least, Most;                    // m from RightHand to Wep_Root while it's in the hand (0, 0: it never is)
    Place Hold;                           // where it's put
    int HoldCount;                        // Wep_Root's places in the clips that hold it
    Place Holds[2];
  };

  const Grip Grips[] = {
    // (the Echoes' baton too)
    { "cpf_baton", 0.03f, 0.19f, { { 0.0472f, 0.0402f, -0.0438f }, { 0.1918f, 0.1302f, 0.7499f, 0.6196f } }, 2,
      { { { 0.0472f, 0.0402f, -0.0438f }, { 0.1918f, 0.1302f, 0.7499f, 0.6196f } },
        { { 0.0802f, 0.0547f, 0.0139f }, { -0.7653f, -0.6064f, -0.1902f, 0.1020f } } } },
    { "cpf_shotgun", 0.15f, 0.32f, { { -0.2081f, 0.0080f, 0.0918f }, { 0.4850f, 0.5752f, 0.4752f, 0.4562f } }, 2,
      { { { -0.2081f, 0.0080f, 0.0918f }, { 0.4850f, 0.5752f, 0.4752f, 0.4562f } },
        { { -0.2015f, 0.0793f, 0.0935f }, { 0.5936f, 0.4385f, 0.4525f, 0.5005f } } } },
    { "apr_11", 0.15f, 0.55f, { { -0.2100f, 0.1643f, 0.0292f }, { 0.5176f, 0.4528f, 0.3256f, 0.6489f } }, 1,
      { { { -0.2100f, 0.1643f, 0.0292f }, { 0.5176f, 0.4528f, 0.3256f, 0.6489f } } } },
    { "cpf_knife", 0.f, 0.f, { { 0.0866f, 0.0321f, 0.0085f }, { 0.5740f, 0.6220f, 0.4383f, 0.3025f } }, 0, {} },
  };

  const float Farthest = 0.55f;           // m: no grip's Wep_Root is farther from the hand
  const float HoldMove = 0.06f;           // m and degrees: this near a hold counts as holding
  const float HoldTurn = 35.f;

  // Null: not known
  inline Grip const* Of(char const* mesh)
  {
    for (Grip const& g : Grips)
      if (!_strnicmp(mesh, g.Mesh, strlen(g.Mesh)))
        return &g;
    return nullptr;
  }

  inline bool Never(Grip const& g)
  {
    return g.Most <= 0.f;
  }

  inline bool InHand(Grip const& g, float apart)
  {
    return !Never(g) && apart >= g.Least && apart <= g.Most;
  }

  // Wep_Root that far from RightHand: that weapon, a kind not known here too, may be in the hand
  inline bool MayHold(char const* mesh, float apart)
  {
    Grip const* g = Of(mesh);
    return g ? InHand(*g, apart) : apart <= Farthest;
  }

  // Wep_Root there in RightHand: one of its holds
  inline bool Holds(Grip const& g, float const* move, float const* turn)
  {
    for (int k = 0; k < g.HoldCount; ++k)
    {
      Place const& p = g.Holds[k];
      float x = move[0] - p.Move[0], y = move[1] - p.Move[1], z = move[2] - p.Move[2];
      float dot = fabsf(turn[0] * p.Turn[0] + turn[1] * p.Turn[1] + turn[2] * p.Turn[2] + turn[3] * p.Turn[3]);
      if (x * x + y * y + z * z <= HoldMove * HoldMove && dot >= cosf(HoldTurn * 0.5f * 0.0174532925f))
        return true;
    }
    return false;
  }
}
