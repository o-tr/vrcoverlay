#pragma once

// Fixed local messages only. Neither the login page nor any text supplied by
// the site, including the title and account name, belongs on this surface.
enum class PlaybackNotice { none, loading, signIn, survey, closeLogin };
