/**
	cntest -- render Contour offline, and read the survey back out of it.

	How many contours a ramp crosses, how far apart they sit, how wide each
	one is drawn, how bright a plane of known slope is shaded, where the sea
	stops and the shoreline runs, and whether flat noisy ground stays blank
	are facts with one right answer each. Every check here drives the REAL
	plugin class through a headless GL context and measures the answer out of
	the picture it made:

		cntest --out /tmp/frame.png     a picture, on the moving terrain card
		cntest --list                   every parameter, its kind and default
		cntest --count                  contours crossed along a ramp: an exact
		                                integer, by the stated boundary rule
		cntest --spacing                adjacent isolines interval / g apart,
		                                whole-pixel and fractional, separately
		cntest --width                  one pen width on slopes spanning 8:1
		                                (the headline claim)
		cntest --hillshade              planes of known slope and aspect shade
		                                to the closed-form cartographic value
		cntest --sea                    water exactly below sea level; the
		                                shoreline centred on its isoline
		cntest --index                  every Nth line, and only those, heavy
		cntest --flat                   a noisy plateau ON a level draws nothing
		cntest --audio                  the music raises the sea, and the onset
		                                detector is primed
		cntest --resize                 a resize mid-run changes nothing it
		                                should not
		cntest --negative               every check above can FAIL
		cntest --software ...           any of them on Apple's software
		                                renderer: what a GitHub macOS runner
		                                gets, its VM having no accelerated GL
		cntest --offline                the checks that need no GL
		cntest --bench                  the render cost
		cntest --dump-shaders DIR       the exact GLSL the plugin compiles
		cntest --pipe                   raw frames in, raw frames out

	Every check takes --size; run each at the raster you care about and at
	320x180, which is CI's. AGENTS.md has one line per check on where each
	tolerance comes from.

	The control mappings, the hillshade and the audio laws the checks predict
	from are stated HERE, from the README's definitions, and never read out
	of Controls.h or the shaders: a constant typed wrong there has to show up
	as a failed check, not as an agreement. The hillshade in particular is
	stated in the cartographer's zenith / slope / aspect form, where the
	shader uses the Lambert vector form -- two statements of one law, which
	agree only if north, the azimuth's direction and the sign of the aspect
	are all right.
*/

#include "Audio.h"
#include "Clock.h"
#include "Contour.h"
#include "Controls.h"
#include "Diag.h"
#include "Shaders.h"

#include <OpenGL/OpenGL.h>
#include <OpenGL/gl3.h>
#include <zlib.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <csignal>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <functional>
#include <map>
#include <set>
#include <sstream>
#include <string>
#include <dirent.h>
#include <sys/stat.h>
#include <unistd.h>
#include <utility>
#include <vector>

namespace
{
namespace pb = contour::perturb;

int g_checks   = 0;
int g_failures = 0;

constexpr double kPi = 3.14159265358979323846;

//---------------------------------------------------------------------------
// A PNG writer. zlib ships with the OS.
//---------------------------------------------------------------------------
void putU32( std::vector< unsigned char >& out, uint32_t value )
{
	out.push_back( static_cast< unsigned char >( value >> 24 ) );
	out.push_back( static_cast< unsigned char >( value >> 16 ) );
	out.push_back( static_cast< unsigned char >( value >> 8 ) );
	out.push_back( static_cast< unsigned char >( value ) );
}

void putChunk( std::vector< unsigned char >& out, const char* type, const std::vector< unsigned char >& data )
{
	putU32( out, static_cast< uint32_t >( data.size() ) );
	const size_t start = out.size();
	out.insert( out.end(), type, type + 4 );
	out.insert( out.end(), data.begin(), data.end() );
	uLong crc = crc32( 0L, Z_NULL, 0 );
	crc       = crc32( crc, out.data() + start, static_cast< uInt >( 4 + data.size() ) );
	putU32( out, static_cast< uint32_t >( crc ) );
}

bool writePng( const std::string& path, int width, int height, const std::vector< unsigned char >& rgba )
{
	std::vector< unsigned char > raw;
	raw.reserve( static_cast< size_t >( height ) * ( 1 + static_cast< size_t >( width ) * 4 ) );
	for( int y = 0; y < height; ++y )
	{
		raw.push_back( 0 );
		const unsigned char* row = rgba.data() + static_cast< size_t >( y ) * width * 4;
		raw.insert( raw.end(), row, row + static_cast< size_t >( width ) * 4 );
	}
	uLongf compressedSize = compressBound( static_cast< uLong >( raw.size() ) );
	std::vector< unsigned char > compressed( compressedSize );
	if( compress2( compressed.data(), &compressedSize, raw.data(), static_cast< uLong >( raw.size() ), 6 ) != Z_OK )
		return false;
	compressed.resize( compressedSize );

	std::vector< unsigned char > png = { 0x89, 'P', 'N', 'G', '\r', '\n', 0x1A, '\n' };
	std::vector< unsigned char > ihdr;
	putU32( ihdr, static_cast< uint32_t >( width ) );
	putU32( ihdr, static_cast< uint32_t >( height ) );
	ihdr.push_back( 8 );
	ihdr.push_back( 6 );
	ihdr.push_back( 0 );
	ihdr.push_back( 0 );
	ihdr.push_back( 0 );
	putChunk( png, "IHDR", ihdr );
	putChunk( png, "IDAT", compressed );
	putChunk( png, "IEND", {} );

	FILE* file = fopen( path.c_str(), "wb" );
	if( file == nullptr )
		return false;
	const size_t written = fwrite( png.data(), 1, png.size(), file );
	fclose( file );
	return written == png.size();
}

//---------------------------------------------------------------------------
// The mappings, stated from the README -- not read out of Controls.h.
//---------------------------------------------------------------------------
namespace stated
{
double scale( double p ) { return 2.0 * p; }
double sigma( double p ) { return 16.0 * p * p; }
double interval( double p ) { return std::max( 1.0 / 512.0, 0.25 * p * p ); }
double lineWidth( double p ) { return 4.0 * p; }
double indexWidth( double p ) { return 6.0 * p; }
double shoreWidth( double p ) { return 6.0 * p; }
double azimuth( double p ) { return 360.0 * p; }
double altitude( double p ) { return 90.0 * p; }
double zFactor( double p ) { return std::pow( 10.0, 2.0 * p - 1.0 ); }
double seaLevel( double p, double scale ) { return p * scale; }
/// The guard: one 8-bit code value of elevation over eight pixels, over
/// max( 1, sigma ) when the height is smoothed.
double guardSlope( double scale, double sigma ) { return scale / ( 255.0 * 8.0 ) / std::max( 1.0, sigma ); }
/// The sea rises by half the height range at full drive.
constexpr double kRiseRange = 0.5;
/// The detector: Level releases in 0.25 s; Onset is four times the rise
/// above a 0.1 s baseline, released in 0.3 s.
constexpr double kLevelRelease = 0.25;
constexpr double kBaselineTime = 0.1;
constexpr double kOnsetRelease = 0.3;
constexpr double kOnsetGain    = 4.0;
} // namespace stated

/// One unit in the last place of a float at magnitude v.
double ulpf( double v )
{
	const float f = static_cast< float >( std::fabs( v ) );
	return static_cast< double >( std::nextafter( f, INFINITY ) - f );
}

//---------------------------------------------------------------------------
// GL plumbing.
//---------------------------------------------------------------------------
/// Accelerated if the machine has it, else whatever 4.1 core context CGL
/// offers -- on a GitHub macOS runner, whose VM has no accelerated OpenGL,
/// that is Apple's software renderer. `software` asks for that renderer
/// outright, so the dev Mac can run what CI runs.
CGLContextObj createContext( bool software )
{
	const CGLPixelFormatAttribute accelerated[] = {
		kCGLPFAOpenGLProfile, static_cast< CGLPixelFormatAttribute >( kCGLOGLPVersion_GL4_Core ),
		kCGLPFAAccelerated,
		kCGLPFAColorSize, static_cast< CGLPixelFormatAttribute >( 24 ),
		kCGLPFAAlphaSize, static_cast< CGLPixelFormatAttribute >( 8 ),
		static_cast< CGLPixelFormatAttribute >( 0 )
	};
	const CGLPixelFormatAttribute anything[] = {
		kCGLPFAOpenGLProfile, static_cast< CGLPixelFormatAttribute >( kCGLOGLPVersion_GL4_Core ),
		kCGLPFAColorSize, static_cast< CGLPixelFormatAttribute >( 24 ),
		kCGLPFAAlphaSize, static_cast< CGLPixelFormatAttribute >( 8 ),
		static_cast< CGLPixelFormatAttribute >( 0 )
	};
	const CGLPixelFormatAttribute generic[] = {
		kCGLPFAOpenGLProfile, static_cast< CGLPixelFormatAttribute >( kCGLOGLPVersion_GL4_Core ),
		kCGLPFARendererID, static_cast< CGLPixelFormatAttribute >( kCGLRendererGenericFloatID ),
		kCGLPFAColorSize, static_cast< CGLPixelFormatAttribute >( 24 ),
		kCGLPFAAlphaSize, static_cast< CGLPixelFormatAttribute >( 8 ),
		static_cast< CGLPixelFormatAttribute >( 0 )
	};

	CGLPixelFormatObj format = nullptr;
	GLint formatCount        = 0;
	if( software )
	{
		if( CGLChoosePixelFormat( generic, &format, &formatCount ) != kCGLNoError || format == nullptr )
			return nullptr;
	}
	else if( CGLChoosePixelFormat( accelerated, &format, &formatCount ) != kCGLNoError || format == nullptr )
	{
		if( CGLChoosePixelFormat( anything, &format, &formatCount ) != kCGLNoError || format == nullptr )
			return nullptr;
	}

	CGLContextObj context = nullptr;
	const CGLError error  = CGLCreateContext( format, nullptr, &context );
	CGLDestroyPixelFormat( format );
	if( error != kCGLNoError )
		return nullptr;

	CGLSetCurrentContext( context );
	return context;
}

GLuint makeTexture( int width, int height, GLint internalFormat, GLenum type, const void* pixels )
{
	GLuint texture = 0;
	glGenTextures( 1, &texture );
	glBindTexture( GL_TEXTURE_2D, texture );
	glTexImage2D( GL_TEXTURE_2D, 0, internalFormat, width, height, 0, GL_RGBA, type, pixels );
	glTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR );
	glTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR );
	glTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE );
	glTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE );
	glBindTexture( GL_TEXTURE_2D, 0 );
	return texture;
}

GLuint makeFramebuffer( GLuint texture )
{
	GLuint fbo = 0;
	glGenFramebuffers( 1, &fbo );
	glBindFramebuffer( GL_FRAMEBUFFER, fbo );
	glFramebufferTexture2D( GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, texture, 0 );
	return fbo;
}

template< typename T >
std::vector< T > flipRows( const std::vector< T >& image, int width, int height )
{
	std::vector< T > flipped( image.size() );
	const size_t stride = static_cast< size_t >( width ) * 4;
	for( int y = 0; y < height; ++y )
		std::copy( image.begin() + static_cast< long >( ( height - 1 - y ) * stride ),
		           image.begin() + static_cast< long >( ( height - y ) * stride ),
		           flipped.begin() + static_cast< long >( y * stride ) );
	return flipped;
}

//---------------------------------------------------------------------------
// Parameters by display name.
//---------------------------------------------------------------------------
struct NamedParameter
{
	std::string name;
	unsigned int index;
	unsigned int type;
	float value;
	float low;
	float high;
};

const char* kindName( const NamedParameter& p )
{
	if( p.index >= Contour::PT_ABOUT_FIRST )
		return "about";
	switch( p.type )
	{
	case FF_TYPE_BOOLEAN: return "bool";
	case FF_TYPE_EVENT: return "event";
	case FF_TYPE_OPTION: return "option";
	case FF_TYPE_INTEGER: return "integer";
	case FF_TYPE_BUFFER: return "buffer";
	case FF_TYPE_TEXT: return "text";
	case FF_TYPE_STANDARD: return "standard";
	case FF_TYPE_RED: return "red";
	case FF_TYPE_GREEN: return "green";
	case FF_TYPE_BLUE: return "blue";
	default: return "other";
	}
}

std::vector< NamedParameter > listParameters( Contour& plugin )
{
	std::vector< NamedParameter > list;
	for( unsigned int i = 0; i < Contour::PT_COUNT; ++i )
	{
		const char* const name = plugin.GetParamName( i );
		NamedParameter p;
		p.name  = name ? name : "?";
		p.index = i;
		p.type  = plugin.GetParamType( i );
		p.value = plugin.GetFloatParameter( i );
		p.low   = 0.0f;
		p.high  = 1.0f;
		//An option's range reads back 0..1 whatever its element count, so
		//the element count is the range. An integer's range is its own.
		if( p.type == FF_TYPE_OPTION )
			p.high = static_cast< float >( std::max( 1u, plugin.GetNumParamElements( i ) ) - 1u );
		else if( p.type == FF_TYPE_INTEGER )
		{
			const RangeStruct r = plugin.GetParamRange( i );
			p.low               = r.min;
			p.high              = r.max;
		}
		list.push_back( p );
	}
	return list;
}

int indexOfParameter( Contour& plugin, const std::string& name )
{
	for( const NamedParameter& p : listParameters( plugin ) )
		if( p.name == name )
			return static_cast< int >( p.index );
	return -1;
}

bool applySetting( Contour& plugin, const std::string& assignment, std::string& error )
{
	const size_t equals = assignment.rfind( '=' );
	if( equals == std::string::npos )
	{
		error = "expected Name=Value";
		return false;
	}
	const std::string name = assignment.substr( 0, equals );
	const int index        = indexOfParameter( plugin, name );
	if( index < 0 )
	{
		error = "no parameter called '" + name + "'";
		return false;
	}
	plugin.SetFloatParameter( static_cast< unsigned int >( index ), std::strtof( assignment.substr( equals + 1 ).c_str(), nullptr ) );
	return true;
}

bool set( Contour& plugin, const char* name, float value )
{
	std::string error;
	char buffer[ 64 ];
	std::snprintf( buffer, sizeof( buffer ), "%.9g", value );
	if( applySetting( plugin, std::string( name ) + "=" + buffer, error ) )
		return true;
	std::fprintf( stderr, "%s\n", error.c_str() );
	return false;
}

//---------------------------------------------------------------------------
// A session: the plugin, its input and output, and a 60 fps clock.
//---------------------------------------------------------------------------
struct Session
{
	Contour plugin;
	int width        = 0;
	int height       = 0;
	double fps       = 60.0;
	bool floatOutput = true;

	GLuint sourceTexture = 0;
	GLuint outputTexture = 0;
	GLuint outputFBO     = 0;
	FFGLTextureStruct inputStruct  = {};
	FFGLTextureStruct* inputs[ 1 ] = { nullptr };
	ProcessOpenGLStruct process    = {};

	void makeTargets()
	{
		sourceTexture = makeTexture( width, height, GL_RGBA32F, GL_FLOAT, nullptr );
		outputTexture = floatOutput ? makeTexture( width, height, GL_RGBA32F, GL_FLOAT, nullptr )
		                            : makeTexture( width, height, GL_RGBA8, GL_UNSIGNED_BYTE, nullptr );
		outputFBO     = makeFramebuffer( outputTexture );

		inputStruct.Width = inputStruct.HardwareWidth = static_cast< FFUInt32 >( width );
		inputStruct.Height = inputStruct.HardwareHeight = static_cast< FFUInt32 >( height );
		inputStruct.Handle                              = sourceTexture;
		inputs[ 0 ]                                     = &inputStruct;

		process.numInputTextures = 1;
		process.inputTextures    = inputs;
		process.HostFBO          = outputFBO;
	}

	void dropTargets()
	{
		if( outputFBO )
			glDeleteFramebuffers( 1, &outputFBO );
		if( outputTexture )
			glDeleteTextures( 1, &outputTexture );
		if( sourceTexture )
			glDeleteTextures( 1, &sourceTexture );
		outputFBO = outputTexture = sourceTexture = 0;
	}

	bool begin( int w, int h )
	{
		width  = w;
		height = h;
		FFGLViewportStruct viewport = {};
		viewport.width              = static_cast< FFUInt32 >( width );
		viewport.height             = static_cast< FFUInt32 >( height );
		if( plugin.InitGL( &viewport ) != FF_SUCCESS )
		{
			std::fprintf( stderr, "InitGL failed -- see the diagnostics log for which shader\n" );
			return false;
		}
		makeTargets();
		return true;
	}

	/// What a host does when the clip changes size: the SAME instance handed
	/// a differently sized input. No DeInitGL.
	void resize( int w, int h )
	{
		dropTargets();
		width  = w;
		height = h;
		makeTargets();
	}

	/// Every bin of the spectrum, as a host would set them.
	void spectrum( const std::vector< float >& bins )
	{
		for( size_t i = 0; i < bins.size(); ++i )
			plugin.SetParamElementValue( Contour::PT_AUDIO_FFT, static_cast< unsigned int >( i ), bins[ i ] );
	}

	bool renderAtTime( double seconds )
	{
		plugin.SetClockScaleForTest( 1.0 );
		plugin.SetTime( seconds );
		glBindFramebuffer( GL_FRAMEBUFFER, outputFBO );
		glViewport( 0, 0, width, height );
		glClearColor( 0.0f, 0.0f, 0.0f, 0.0f );
		glClear( GL_COLOR_BUFFER_BIT );
		const bool ok = plugin.ProcessOpenGL( &process ) == FF_SUCCESS;
		if( !ok )
			std::fprintf( stderr, "ProcessOpenGL failed at t = %.4f\n", seconds );
		return ok;
	}

	bool renderAt( int64_t frame )
	{
		return renderAtTime( static_cast< double >( frame ) / fps );
	}

	void upload( const std::vector< unsigned char >& pixels )
	{
		const std::vector< unsigned char > flipped = flipRows( pixels, width, height );
		glBindTexture( GL_TEXTURE_2D, sourceTexture );
		glTexSubImage2D( GL_TEXTURE_2D, 0, 0, 0, width, height, GL_RGBA, GL_UNSIGNED_BYTE, flipped.data() );
		glBindTexture( GL_TEXTURE_2D, 0 );
	}

	void upload( const std::vector< float >& pixels )
	{
		const std::vector< float > flipped = flipRows( pixels, width, height );
		glBindTexture( GL_TEXTURE_2D, sourceTexture );
		glTexSubImage2D( GL_TEXTURE_2D, 0, 0, 0, width, height, GL_RGBA, GL_FLOAT, flipped.data() );
		glBindTexture( GL_TEXTURE_2D, 0 );
	}

	bool render( int64_t frame, const std::vector< unsigned char >& pixels )
	{
		upload( pixels );
		return renderAt( frame );
	}

	bool render( int64_t frame, const std::vector< float >& pixels )
	{
		upload( pixels );
		return renderAt( frame );
	}

	std::vector< unsigned char > readBack()
	{
		std::vector< unsigned char > pixels( static_cast< size_t >( width ) * height * 4 );
		glBindFramebuffer( GL_FRAMEBUFFER, outputFBO );
		glPixelStorei( GL_PACK_ALIGNMENT, 1 );
		glReadPixels( 0, 0, width, height, GL_RGBA, GL_UNSIGNED_BYTE, pixels.data() );
		return flipRows( pixels, width, height );
	}

	/// The whole output, top row first, as floats.
	std::vector< float > readBackFloat()
	{
		std::vector< float > pixels( static_cast< size_t >( width ) * height * 4 );
		glBindFramebuffer( GL_FRAMEBUFFER, outputFBO );
		glPixelStorei( GL_PACK_ALIGNMENT, 1 );
		glReadPixels( 0, 0, width, height, GL_RGBA, GL_FLOAT, pixels.data() );
		return flipRows( pixels, width, height );
	}

	void end()
	{
		plugin.DeInitGL();
		dropTargets();
	}
};

const char* verdict( bool ok )
{
	return ok ? "ok" : "FAIL";
}

int report( bool ok, bool quiet, const char* format, ... ) __attribute__( ( format( printf, 3, 4 ) ) );
int report( bool ok, bool quiet, const char* format, ... )
{
	++g_checks;
	if( !ok )
		++g_failures;
	//Quiet is a negative control's run: its failures are the point, and the
	//summary line says so. --perturb runs the same thing verbosely.
	if( !quiet )
	{
		va_list args;
		va_start( args, format );
		std::vprintf( format, args );
		va_end( args );
		std::printf( "  %s\n", verdict( ok ) );
	}
	return ok ? 0 : 1;
}

/// A picture whose red, green and blue are all the elevation at each pixel,
/// alpha 1, top row first. `h( x, north )` takes the column and the row
/// counted up from the bottom, so north is up as on a map.
std::vector< float > terrain( int width, int height, const std::function< double( int, int ) >& h )
{
	std::vector< float > img( static_cast< size_t >( width ) * height * 4 );
	for( int r = 0; r < height; ++r )
		for( int x = 0; x < width; ++x )
		{
			const float v = static_cast< float >( h( x, height - 1 - r ) );
			float* px     = img.data() + ( static_cast< size_t >( r ) * width + x ) * 4;
			px[ 0 ] = px[ 1 ] = px[ 2 ] = v;
			px[ 3 ]                     = 1.0f;
		}
	return img;
}

/// The parameter values every check starts from: the height is the red
/// channel exactly (no luma weights to round), Height Scale 1, no smoothing,
/// interval 1/16, lines 1.2 px in black on white paper, index lines the same
/// width, no relief, no tints, no sea (level 0, and nothing is below 0), no
/// shoreline, no audio rise, no mix. Each check moves what it is about.
struct Baseline
{
	float source      = 1.0f;//Red
	float heightScale = 0.5f;//1
	float invert      = 0.0f;
	float smooth     = 0.0f;
	float interval   = 0.5f; //1/16
	float lineWidth  = 0.3f; //1.2 px
	float indexWidth = 0.2f; //1.2 px
	float indexEvery = 10.0f;
	float contours   = 1.0f;
	float hillshade  = 0.0f;
	float azimuth    = 0.875f;
	float altitude   = 0.5f;
	float zFactor    = 0.5f;
	float seaLevel   = 0.0f;
	float audioRise  = 0.0f;
	float audioMode  = 0.0f;
	float audioBand  = 0.0f;
	float shoreWidth = 0.0f;
	float water[ 3 ] = { 0.0f, 0.0f, 1.0f };
};

void apply( Contour& p, const Baseline& b )
{
	set( p, "Height Source", b.source );
	set( p, "Height Scale", b.heightScale );
	set( p, "Invert", b.invert );
	set( p, "Smooth", b.smooth );
	set( p, "Interval", b.interval );
	set( p, "Index Every", b.indexEvery );
	set( p, "Line Width", b.lineWidth );
	set( p, "Index Width", b.indexWidth );
	set( p, "Line Colour", 0.0f );
	set( p, "Line_Green", 0.0f );
	set( p, "Line_Blue", 0.0f );
	set( p, "Contours On", b.contours );
	set( p, "Hillshade", b.hillshade );
	set( p, "Azimuth", b.azimuth );
	set( p, "Altitude", b.altitude );
	set( p, "Z Factor", b.zFactor );
	set( p, "Tint Mode", 2.0f );
	set( p, "Tint Strength", 0.0f );
	set( p, "Sea Level", b.seaLevel );
	set( p, "Audio Rise", b.audioRise );
	set( p, "Water Colour", b.water[ 0 ] );
	set( p, "Water_Green", b.water[ 1 ] );
	set( p, "Water_Blue", b.water[ 2 ] );
	set( p, "Shore Width", b.shoreWidth );
	set( p, "Audio Mode", b.audioMode );
	set( p, "Audio Band", b.audioBand );
	set( p, "Paper Colour", 1.0f );
	set( p, "Paper_Green", 1.0f );
	set( p, "Paper_Blue", 1.0f );
	set( p, "Mix", 1.0f );
}

/// Render one still terrain and read it back. The plugin is a pure function
/// of the frame apart from the audio drive, so one frame is the picture.
bool renderTerrain( int width, int height, const Baseline& b, int perturb, const std::vector< float >& img, std::vector< float >& out )
{
	Session s;
	apply( s.plugin, b );
	s.plugin.SetPerturbForTest( perturb );
	if( !s.begin( width, height ) )
		return false;
	const bool ok = s.render( 0, img );
	if( ok )
		out = s.readBackFloat();
	s.end();
	return ok;
}

/// Ink along one row: 1 - red, on white paper with black lines.
std::vector< double > inkRow( const std::vector< float >& out, int width, int row, int channel = 0, double scaleBy = 1.0 )
{
	std::vector< double > ink( static_cast< size_t >( width ) );
	for( int x = 0; x < width; ++x )
		ink[ static_cast< size_t >( x ) ] = ( 1.0 - out[ ( static_cast< size_t >( row ) * width + x ) * 4 + channel ] ) / scaleBy;
	return ink;
}

/// A run of inked pixels along a row: its mass (the coverage summed across
/// it, which for a straight line crossing the row at right angles is the
/// line's width) and its centroid, in pixel-centre coordinates (pixel x has
/// its centre at x).
struct Run
{
	int first, last;
	double mass;
	double centroid;
};

std::vector< Run > runsOf( const std::vector< double >& ink )
{
	std::vector< Run > runs;
	const int n = static_cast< int >( ink.size() );
	for( int x = 0; x < n; )
	{
		if( ink[ static_cast< size_t >( x ) ] <= 0.0 )
		{
			++x;
			continue;
		}
		Run r { x, x, 0.0, 0.0 };
		double moment = 0.0;
		while( x < n && ink[ static_cast< size_t >( x ) ] > 0.0 )
		{
			r.mass += ink[ static_cast< size_t >( x ) ];
			moment += x * ink[ static_cast< size_t >( x ) ];
			r.last = x++;
		}
		r.centroid = moment / r.mass;
		runs.push_back( r );
	}
	return runs;
}

/// How far a sampled stroke's centroid can sit from the stroke's centre
/// line, from the lattice alone: the coverage is the stroke box convolved
/// with the pixel box, so its first moment over unit-spaced samples is the
/// centre plus the mean of a unit sawtooth over the stroke width. Whole
/// periods integrate to zero; the fraction r = frac( w ) left over integrates
/// to at most r ( 1 - r ) / 2. Zero for an integer width.
double latticeCentroidBound( double w )
{
	const double r = w - std::floor( w );
	return r * ( 1.0 - r ) / ( 2.0 * w );
}

/// How much a stroke's centroid can move from float rounding of the distance
/// on the page: each covered pixel's coverage moves by at most `eps` (its
/// slope in d is 1), the moment arm is at most ( w + 1 ) / 2, and at most
/// w + 2 pixels are covered.
double floatCentroidBound( double w, double eps )
{
	return ( w + 2.0 ) * ( w + 1.0 ) * 0.5 * eps / w;
}

/// The per-pixel error of d = | h - L | / g in float, for elevations up to
/// hmax and a slope of g per pixel: h, L and h - L each round (3 ulp at
/// hmax), the slope's two samples round (half an ulp each, halved by the
/// central difference, relative to g -- scaled by d, bounded by the line's
/// reach), the division rounds, and the readback of 1 - coverage rounds.
double distanceEps( double hmax, double g, double reach )
{
	const double u = ulpf( hmax );
	return 3.0 * u / g + reach * ( u / g + 2.0 * std::ldexp( 1.0, -24 ) ) + 2.0 * std::ldexp( 1.0, -24 );
}

//---------------------------------------------------------------------------
// --count
//
// A linear ramp h( x ) = h0 + g x along every row. The levels are k I, and a
// contour is crossed wherever a level lies strictly between the first and
// the last pixel centre. So the count is an integer with no tolerance:
//
//     n = #{ k : h( 0 ) < k I < h( W - 1 ) }
//       = floor( h( W - 1 ) / I ) - floor( h( 0 ) / I )   (neither end on a level)
//
// which is floor( R / I ) or floor( R / I ) + 1 for a ramp of range R,
// according as frac( h( 0 ) / I ) + frac( R / I ) is below 1 or not. That
// is the boundary rule. A precondition keeps every level at least a stroke
// and a pixel from either end, so no stroke is cut by the frame edge and no
// level just outside the ends leaves ink inside them.
//---------------------------------------------------------------------------
int runCount( int width, int height, int perturb = 0, bool quiet = false )
{
	int failures = 0;
	Baseline b;
	const double I  = stated::interval( b.interval );
	const double w  = stated::lineWidth( b.lineWidth );
	const double margin = 0.5 * w + 1.5;

	//( nominal spacing in px, fraction of an interval at the first pixel ).
	//The spacing is then adjusted so the ramp spans N + 1/2 intervals
	//exactly: the start's and the end's fractions sit half an interval
	//apart, on opposite sides of 1/2 -- so the boundary rule is exercised
	//both ways (+0 and +1), and levels at ( k + 1/2 ) I would count one
	//more or one fewer, never the same.
	//The last two at Height Scale 0.75 and 0.25 (elevation 1.5 and 0.5 times
	//the channel): the picture carries h / scale, the plugin multiplies back.
	const double cases[][ 3 ] = { { 7.0, 0.25, 0.5 }, { 9.5, 0.75, 0.5 }, { 12.25, 0.25, 0.5 }, { 16.0, 0.75, 0.5 },
		                          { 6.5, 0.25, 0.5 }, { 11.0, 0.75, 0.75 }, { 8.5, 0.25, 0.25 } };
	int done = 0;
	for( const auto& c : cases )
	{
		b.heightScale       = static_cast< float >( c[ 2 ] );
		const double hscale = stated::scale( b.heightScale );
		const int N     = static_cast< int >( std::floor( ( width - 1 ) / c[ 0 ] ) );
		const double s  = ( width - 1 ) / ( N + 0.5 );
		const double g  = I / s;
		const double h0 = ( 1.0 + c[ 1 ] ) * I;
		const double hEnd = h0 + g * ( width - 1 );
		std::vector< float > img = terrain( width, height, [ & ]( int x, int ) { return ( h0 + g * x ) / hscale; } );

		//Stated count and the precondition.
		int expected = 0;
		bool clear   = N >= 3;
		for( int k = static_cast< int >( std::floor( h0 / I ) ); k <= static_cast< int >( std::ceil( hEnd / I ) ); ++k )
		{
			const double xk = ( k * I - h0 ) / g;
			if( xk > 0.0 && xk < width - 1 )
				++expected;
			if( std::fabs( xk ) < margin || std::fabs( xk - ( width - 1 ) ) < margin )
				clear = false;
		}
		if( !clear )
			continue;
		const double R    = hEnd - h0;
		const int floorRI = static_cast< int >( std::floor( R / I ) );
		const double f0 = h0 / I - std::floor( h0 / I ), fr = R / I - std::floor( R / I );
		const int rule  = floorRI + ( f0 + fr >= 1.0 ? 1 : 0 );

		std::vector< float > out;
		if( !renderTerrain( width, height, b, perturb, img, out ) )
			return failures + 1;
		int worstRow = expected;
		bool all     = true;
		for( int row : { 0, height / 2, height - 1 } )
		{
			const int n = static_cast< int >( runsOf( inkRow( out, width, row ) ).size() );
			if( n != expected )
			{
				all      = false;
				worstRow = n;
			}
		}
		++done;
		failures += report( all && rule == expected, quiet,
		                    "count: spacing %6.3f px, R/I = %6.3f, Height Scale x%.2f: %d contours crossed, stated %d (floor(R/I) = %d, +%d by the boundary rule)",
		                    s, R / I, hscale, worstRow, expected, floorRI, rule - floorRI );
	}
	failures += report( done >= 5, quiet, "count: %d ramps met the precondition (a stroke and a pixel clear of both ends)", done );
	return failures;
}

//---------------------------------------------------------------------------
// --spacing
//
// A ramp of gradient g: adjacent isolines interval / g apart, measured as
// the distance between the centroids of their strokes. Two different checks:
//
//   whole-pixel   s an integer and every level on a pixel centre: the stroke
//                 is sampled symmetrically about its centre, so the centroid
//                 is the centre exactly and only float rounding moves it.
//   fractional    s not an integer and the levels anywhere: each centroid is
//                 off by at most the lattice's sawtooth bound for the stroke
//                 width (latticeCentroidBound), plus rounding.
//
// Each checks every centroid against its level's position, every adjacent
// spacing against s, and the least-squares spacing over the whole ramp.
//---------------------------------------------------------------------------
int runSpacing( int width, int height, int perturb = 0, bool quiet = false )
{
	int failures = 0;
	Baseline b;
	const double I = stated::interval( b.interval );
	const double w = stated::lineWidth( b.lineWidth );

	struct Case
	{
		double s;
		bool whole;
		double phase;
	};
	const Case cases[] = { { 8.0, true, 0.0 }, { 12.0, true, 0.0 }, { 16.0, true, 0.0 },
		                   { 7.3, false, 0.37 }, { 10.6, false, 0.81 }, { 13.9, false, 0.12 } };
	for( const Case& c : cases )
	{
		const double g  = I / c.s;
		//Whole: level k at column x0 + k s exactly, x0 an integer. Fractional:
		//the first level at a fraction of a pixel.
		const double x0 = c.whole ? 5.0 : 5.0 + c.phase;
		const double h0 = 2.0 * I;//elevation at x0: level k = 2
		std::vector< float > img = terrain( width, height, [ & ]( int x, int ) { return h0 + g * ( x - x0 ); } );
		std::vector< float > out;
		if( !renderTerrain( width, height, b, perturb, img, out ) )
			return failures + 1;

		const double hmax = h0 + g * width;
		const double eps  = distanceEps( hmax, g, 0.5 * w + 1.0 );
		const double tol  = ( c.whole ? 0.0 : latticeCentroidBound( w ) ) + floatCentroidBound( w, eps );

		const std::vector< Run > runs = runsOf( inkRow( out, width, height / 2 ) );
		double worstPos = 0.0, worstStep = 0.0;
		int matched     = 0;
		std::vector< std::pair< double, double > > fit;//( k, centroid )
		for( const Run& r : runs )
		{
			//The first and last columns' slope is a one-sided difference
			//(the clamp repeats the edge texel), half the true slope, so a
			//stroke reaching them is cut there: not measured. One that
			//reaches them always inks its neighbour, so this is the test.
			if( r.first <= 1 || r.last >= width - 2 )
				continue;
			const double k   = std::round( ( r.centroid - x0 ) / c.s );
			const double pos = x0 + k * c.s;
			worstPos         = std::max( worstPos, std::fabs( r.centroid - pos ) );
			fit.emplace_back( k, r.centroid );
			++matched;
		}
		for( size_t i = 1; i < fit.size(); ++i )
			worstStep = std::max( worstStep, std::fabs( ( fit[ i ].second - fit[ i - 1 ].second ) / ( fit[ i ].first - fit[ i - 1 ].first ) - c.s ) );
		double sk = 0, sc = 0, skk = 0, skc = 0;
		for( const auto& f : fit )
		{
			sk += f.first;
			sc += f.second;
			skk += f.first * f.first;
			skc += f.first * f.second;
		}
		const double n     = static_cast< double >( fit.size() );
		const double slope = n > 1 ? ( n * skc - sk * sc ) / ( n * skk - sk * sk ) : 0.0;
		//The fit's error: the least-squares slope is sum( k - kbar ) e_k /
		//sum( k - kbar )^2, and every |e_k| <= tol, so it is off by at most
		//tol sum| k - kbar | / sum( k - kbar )^2 -- exactly, for these k.
		double absDev = 0.0, sqDev = 0.0;
		for( const auto& f : fit )
		{
			absDev += std::fabs( f.first - sk / n );
			sqDev += ( f.first - sk / n ) * ( f.first - sk / n );
		}
		const double fitTol = sqDev > 0.0 ? tol * absDev / sqDev : 0.0;

		const bool enough = matched >= 5;
		failures += report( enough && worstPos <= tol && worstStep <= 2.0 * tol && std::fabs( slope - c.s ) <= fitTol, quiet,
		                    "spacing: %-10s s = %5.2f px: %2d isolines, centroid off %.2e (tol %.2e), step off %.2e (tol %.2e), fitted %.5f px (tol %.1e)",
		                    c.whole ? "whole-px" : "fractional", c.s, matched, worstPos, tol, worstStep, 2.0 * tol, slope, fitTol );
	}
	return failures;
}

/// The generalising Gaussian as the README states it: sigma = 16 p^2, radius
/// ceil( 3 sigma ), renormalised over what is kept. Index k is distance k.
std::vector< double > statedWeights( double sigma )
{
	const int radius = sigma > 0.0 ? std::min( 48, static_cast< int >( std::ceil( 3.0 * sigma ) ) ) : 0;
	std::vector< double > w( static_cast< size_t >( radius + 1 ) );
	double total = 0.0;
	for( int k = 0; k <= radius; ++k )
	{
		w[ static_cast< size_t >( k ) ] = radius == 0 ? 1.0 : std::exp( -0.5 * k * k / ( sigma * sigma ) );
		total += k == 0 ? w[ static_cast< size_t >( k ) ] : 2.0 * w[ static_cast< size_t >( k ) ];
	}
	for( double& v : w )
		v /= total;
	return w;
}

//---------------------------------------------------------------------------
// --width -- the headline claim.
//
// One terrain whose slope runs 8:1 across the frame, constant down every
// column: a plane at g0 for the western third, a plane at 8 g0 for the
// eastern third, and between them a quadratic that joins the two with a
// continuous slope. Every stroke crosses the row at right angles, so its
// mass along the row is its width. The claim: every contour is the same
// width on the page -- Line Width, or Index Width for an index contour --
// on the steep side, the gentle side and the bend alike. Dropping the
// division by |grad h| makes the width follow 1 / slope and must fail by a
// factor of up to eight.
//
// The tolerance is the distance estimate's, derived per stroke. On a
// curved profile |h - L| / |h'| is the true distance times
// ( 1 - kappa d / 2 + ... ), kappa = |h''| / h', so each covered sample's
// coverage moves by at most kappa d^2 / 2 (the coverage is 1-Lipschitz in
// d); at most four samples sit on the stroke's two one-pixel ramps, at
// d <= ( w + 1 ) / 2, so the mass moves by at most kappa ( w + 1 )^2 / 2,
// with kappa the largest over the stroke's reach plus a pixel (the central
// difference's). On the planes kappa = 0 and only float rounding is left.
//---------------------------------------------------------------------------
int runWidth( int width, int height, int perturb = 0, bool quiet = false )
{
	int failures = 0;
	for( const float smooth : { 0.0f, 0.5f } )
	{
		Baseline b;
		b.smooth     = smooth;
		b.indexEvery = 5.0f;
		b.indexWidth = 0.4f;//2.4 px
		const double I  = stated::interval( b.interval );
		const double w  = stated::lineWidth( b.lineWidth );
		const double wi = stated::indexWidth( b.indexWidth );
		const int every = static_cast< int >( b.indexEvery );

		const int m     = 16;//past the blur's reach of the frame edge, ceil( 3 sigma ) = 6
		const double D  = width - 1 - 2 * m;
		const double L1 = D / 3.0, L2 = 2.0 * D / 3.0;//where the bend starts and ends
		const double g0 = I / 32.0;                    //32 px between contours on the gentle side, 4 on the steep
		const double a  = 7.0 * g0 / ( 2.0 * ( L2 - L1 ) );
		auto slopeAt    = [ & ]( double u ) { return u <= L1 ? g0 : u >= L2 ? 8.0 * g0 : g0 + 2.0 * a * ( u - L1 ); };
		auto curveAt    = [ & ]( double u ) { return u <= L1 || u >= L2 ? 0.0 : 2.0 * a; };
		auto hOf        = [ & ]( double u ) {
			const double b1 = std::min( u, L1 ), b2 = std::clamp( u, L1, L2 ) - L1, b3 = std::max( u, L2 ) - L2;
			return 3.0 * I + g0 * b1 + ( g0 * b2 + a * b2 * b2 ) + 8.0 * g0 * b3;
		};
		std::vector< float > img = terrain( width, height, [ & ]( int x, int ) { return hOf( x - m ); } );
		std::vector< float > out;
		if( !renderTerrain( width, height, b, perturb, img, out ) )
			return failures + 1;

		const double hmax = hOf( width ) + 1.0;
		const std::vector< Run > runs = runsOf( inkRow( out, width, height / 2 ) );
		double worstRatio = 0.0, worstErr = 0.0, worstTol = 0.0, minSlope = 1e9, maxSlope = 0.0, minW = 1e9, maxW = 0.0;
		int measured = 0, indexSeen = 0;
		for( const Run& r : runs )
		{
			if( r.first < m || r.last > width - 1 - m )
				continue;
			//Which level: the elevation at the centroid, on the stated profile.
			const double u      = r.centroid - m;
			const int k         = static_cast< int >( std::lround( hOf( u ) / I ) );
			const bool isIndex  = ( ( k % every ) + every ) % every == 0;
			const double expect = isIndex ? wi : w;
			//The smoothing spreads the bend's curvature by its own radius.
			const double reach  = 0.5 * ( expect + 1.0 ) + 1.0 + static_cast< double >( statedWeights( stated::sigma( smooth ) ).size() - 1 );
			double kappa        = 0.0;
			for( double v = u - reach; v <= u + reach; v += 0.25 )
				kappa = std::max( kappa, curveAt( v ) / slopeAt( v ) );
			const double slope = slopeAt( u );
			const double tol   = 0.5 * kappa * ( expect + 1.0 ) * ( expect + 1.0 )
			                   + ( expect + 2.0 ) * distanceEps( hmax, slope, 0.5 * expect + 1.0 );
			const double err = std::fabs( r.mass - expect );
			if( err / tol > worstRatio )
			{
				worstRatio = err / tol;
				worstErr   = err;
				worstTol   = tol;
			}
			minSlope = std::min( minSlope, slope );
			maxSlope = std::max( maxSlope, slope );
			if( !isIndex )
			{
				minW = std::min( minW, r.mass );
				maxW = std::max( maxW, r.mass );
			}
			indexSeen += isIndex ? 1 : 0;
			++measured;
		}
		const bool spans = maxSlope >= 8.0 * minSlope * ( 1.0 - 1e-12 );
		failures += report( measured >= 10 && indexSeen >= 2 && spans && worstRatio <= 1.0, quiet,
		                    "width: Smooth %.2f: %d contours (%d index) on slopes %.2f:1, line widths %.4f..%.4f px (stated %.2f); the closest to its bound: %.2e against %.2e",
		                    smooth, measured, indexSeen, maxSlope / std::max( minSlope, 1e-12 ), minW, maxW, w, worstErr, worstTol );
	}
	return failures;
}

//---------------------------------------------------------------------------
// --hillshade
//
// Planes h = c + a x + b y (x east, y north, in pixels), shaded alone: white
// paper, no tints, no lines, Hillshade 1, so every pixel IS the hillshade.
// The expectation is the cartographer's formula, stated here in its own
// form:
//
//     hs = cos( zenith ) cos( slope ) + sin( zenith ) sin( slope ) cos( azimuth - aspect )
//
// with zenith = 90 - altitude, the surface lifted by Z Factor times the
// frame height, slope = atan |grad z|, and aspect the compass bearing of the
// downhill direction, clockwise from north. Clamped at 0.
//
// Tolerance: the planes' elevations are rounded to float on the way in
// (half an ulp at the largest), so each gradient component is off by at
// most half an ulp, lifted by Z H into the slope; |d hs / d z_i| <= 1; plus
// a few ulps of normalize, dot and the light's uniform.
//---------------------------------------------------------------------------
double statedHillshade( double zx, double zy, double azimuthDeg, double altitudeDeg )
{
	const double zenith = ( 90.0 - altitudeDeg ) * kPi / 180.0;
	const double az     = azimuthDeg * kPi / 180.0;
	const double grad   = std::sqrt( zx * zx + zy * zy );
	const double slope  = std::atan( grad );
	const double aspect = grad > 0.0 ? std::atan2( -zx, -zy ) : 0.0;//compass bearing of ( east, north ) = -grad
	const double hs     = std::cos( zenith ) * std::cos( slope ) + std::sin( zenith ) * std::sin( slope ) * std::cos( az - aspect );
	return std::max( 0.0, hs );
}

int runHillshade( int width, int height, int perturb = 0, bool quiet = false )
{
	int failures = 0;
	struct Case
	{
		double slopeDeg, aspectDeg;//of the plane, downhill bearing
		float azimuth, altitude, zFactor;
	};
	const Case cases[] = {
		{ 0.0, 0.0, 0.875f, 0.5f, 0.5f },     //flat: sin( 45 ) everywhere
		{ 30.0, 315.0, 0.875f, 0.5f, 0.5f },  //facing the light
		{ 30.0, 135.0, 0.875f, 0.5f, 0.5f },  //facing away
		{ 30.0, 45.0, 0.875f, 0.5f, 0.5f },   //side-lit
		{ 20.0, 0.0, 0.875f, 0.5f, 0.5f },    //facing north
		{ 20.0, 90.0, 0.875f, 0.5f, 0.5f },   //facing east
		{ 60.0, 135.0, 0.875f, 0.5f, 0.5f },  //steep, facing away: clamped at 0
		{ 25.0, 170.0, 0.5f, 0.3333333f, 0.5f },//light from the south at 30 degrees
		{ 25.0, 250.0, 0.125f, 0.6666667f, 0.5f },
		{ 10.0, 300.0, 0.875f, 0.5f, 0.75f },  //Z Factor 10^0.5
	};
	for( const Case& c : cases )
	{
		Baseline b;
		b.contours  = 0.0f;
		b.hillshade = 1.0f;
		b.azimuth   = c.azimuth;
		b.altitude  = c.altitude;
		b.zFactor   = c.zFactor;
		const double Z   = stated::zFactor( c.zFactor );
		const double lift = Z * height;
		//The plane's gradient in elevation per pixel, from the slope and the
		//downhill bearing: grad h points UPHILL, opposite the aspect.
		const double t  = std::tan( c.slopeDeg * kPi / 180.0 ) / lift;
		const double ga = -t * std::sin( c.aspectDeg * kPi / 180.0 );//east
		const double gb = -t * std::cos( c.aspectDeg * kPi / 180.0 );//north
		double lo = std::min( { 0.0, ga * ( width - 1 ), gb * ( height - 1 ), ga * ( width - 1 ) + gb * ( height - 1 ) } );
		const double c0 = 0.25 - lo;
		std::vector< float > img = terrain( width, height, [ & ]( int x, int y ) { return c0 + ga * x + gb * y; } );
		std::vector< float > out;
		if( !renderTerrain( width, height, b, perturb, img, out ) )
			return failures + 1;

		double hmax = c0 + std::fabs( ga ) * width + std::fabs( gb ) * height;
		const double expected = statedHillshade( lift * ga, lift * gb, stated::azimuth( c.azimuth ), stated::altitude( c.altitude ) );
		const double tol      = lift * std::sqrt( 2.0 ) * 0.5 * ulpf( hmax ) + 16.0 * std::ldexp( 1.0, -24 );
		//The border's slope is a one-sided difference over one pixel, not
		//halved: a full ulp per component there.
		const double edgeTol = lift * std::sqrt( 2.0 ) * ulpf( hmax ) + 16.0 * std::ldexp( 1.0, -24 );
		double worst = 0.0, worstEdge = 0.0;
		for( int r = 0; r < height; ++r )
			for( int x = 0; x < width; ++x )
			{
				const bool border = r == 0 || x == 0 || r == height - 1 || x == width - 1;
				for( int ch = 0; ch < 3; ++ch )
				{
					const double e = std::fabs( out[ ( static_cast< size_t >( r ) * width + x ) * 4 + ch ] - expected );
					( border ? worstEdge : worst ) = std::max( border ? worstEdge : worst, e );
				}
			}
		failures += report( worst <= tol && worstEdge <= edgeTol, quiet,
		                    "hillshade: slope %4.1f facing %5.1f, light %5.1f at %4.1f, Z %.2f: stated %.6f, worst error %.2e (tol %.2e), on the border %.2e (tol %.2e)",
		                    c.slopeDeg, c.aspectDeg, stated::azimuth( c.azimuth ), stated::altitude( c.altitude ), Z, expected, worst, tol, worstEdge, edgeTol );
	}
	return failures;
}

//---------------------------------------------------------------------------
// --sea
//
// Water is h < sea level, exactly: a terrain of a hill, a basin and a
// plateau lying EXACTLY at sea level (which is land: not below), rendered
// with water black and paper white, so every pixel's red is 1 or 0 and must
// be 0 exactly where the stated elevation at that pixel is below the sea.
// No smoothing, so the elevation the shader sees is the float the harness
// wrote. No tolerance.
//
// The shoreline is the isoline at sea level: on a ramp along x, and one
// along y, with water and paper both white, the stroke is the only ink. Its
// centroid sits on the ramp's sea-level position to within the lattice's
// sawtooth bound for the stroke's width plus rounding -- the spec asks for
// half a pixel, and the derived bound is tighter, so that is what is used.
//---------------------------------------------------------------------------
int runSea( int width, int height, int perturb = 0, bool quiet = false )
{
	int failures = 0;
	{
		Baseline b;
		b.contours       = 0.0f;
		b.seaLevel       = 0.4f;
		const float S    = static_cast< float >( stated::seaLevel( b.seaLevel, stated::scale( 0.5 ) ) );
		const double cx  = 0.35 * width, cy = 0.5 * height, R = 0.3 * height;
		auto hAt = [ & ]( int x, int y ) -> double {
			if( x > width * 3 / 4 )
				return S;//the plateau, at sea level exactly
			const double dx = x - cx, dy = y - cy;
			return 0.1 + 0.6 * std::exp( -( dx * dx + dy * dy ) / ( 2.0 * R * R ) ) + 0.2 * x / width;
		};
		std::vector< float > img = terrain( width, height, hAt );
		std::vector< float > out;
		if( !renderTerrain( width, height, b, perturb, img, out ) )
			return failures + 1;
		int wrong = 0, water = 0, land = 0, onLevel = 0;
		for( int r = 0; r < height; ++r )
			for( int x = 0; x < width; ++x )
			{
				const float h     = img[ ( static_cast< size_t >( r ) * width + x ) * 4 ];
				const bool below  = h < S;
				const float red   = out[ ( static_cast< size_t >( r ) * width + x ) * 4 ];
				const bool isSea  = red == 0.0f;
				const bool isLand = red == 1.0f;
				if( below ? !isSea : !isLand )
					++wrong;
				water += below ? 1 : 0;
				land += below ? 0 : 1;
				onLevel += h == S ? 1 : 0;
			}
		failures += report( wrong == 0 && water > 0 && land > 0 && onLevel > 0, quiet,
		                    "sea: %d water and %d land pixels (%d exactly at sea level, land): %d misclassified", water, land, onLevel, wrong );
	}

	for( const float shore : { 0.3f, 0.5f } )
		for( const bool alongX : { true, false } )
			for( const double phase : { 0.0, 0.37 } )
			{
				Baseline b;
				b.contours   = 0.0f;
				b.seaLevel   = 0.5f;
				b.shoreWidth = shore;
				b.water[ 0 ] = b.water[ 1 ] = b.water[ 2 ] = 1.0f;
				const double S  = static_cast< float >( stated::seaLevel( b.seaLevel, stated::scale( 0.5 ) ) );
				const double ws = stated::shoreWidth( shore );
				const int n     = alongX ? width : height;
				const double g  = 1.0 / 64.0;
				//The sea-level isoline at pixel centre n/2 + phase (counted
				//from the west, or from the south).
				const double xs = std::floor( 0.5 * n ) + phase;
				std::vector< float > img = terrain( width, height, [ & ]( int x, int y ) { return S + g * ( ( alongX ? x : y ) - xs ); } );
				std::vector< float > out;
				if( !renderTerrain( width, height, b, perturb, img, out ) )
					return failures + 1;
				//The stroke's colour is 0.4 of the water's, so ink = ( 1 - v ) / 0.6.
				std::vector< double > profile( static_cast< size_t >( n ) );
				for( int i = 0; i < n; ++i )
				{
					const int x = alongX ? i : width / 2;
					const int r = alongX ? height / 2 : height - 1 - i;
					profile[ static_cast< size_t >( i ) ] = ( 1.0 - out[ ( static_cast< size_t >( r ) * width + x ) * 4 ] ) / 0.6;
				}
				const std::vector< Run > runs = runsOf( profile );
				const double eps = distanceEps( S + g * n, g, 0.5 * ws + 1.0 ) + 4.0 * ulpf( 1.0 ) / 0.6;
				const double tol = latticeCentroidBound( ws ) + floatCentroidBound( ws, eps );
				const bool one   = runs.size() == 1;
				const double off = one ? runs[ 0 ].centroid - xs : 1e9;
				failures += report( one && std::fabs( off ) <= tol && tol <= 0.5, quiet,
				                    "sea: shoreline %.1f px, isoline running %s at +%.2f px: stroke centred %+.2e px off (tol %.2e; spec 0.5)",
				                    ws, alongX ? "north-south" : "east-west ", phase, off, tol );
			}

	//Height Source and Invert, read through the same stroke: a ramp in ONE
	//channel, the others 0, so the elevation is that channel times its Rec.
	//709 weight (Luma) or one minus it (Invert). The shoreline then lands
	//where the stated weight puts the sea level, which a weight wrong in its
	//fourth figure moves by more than the tolerance: the ramp is gentle
	//(1/512 of elevation a pixel, twice the guard) and the stroke 3 px wide,
	//an integer, so the lattice contributes nothing.
	{
		struct Case
		{
			const char* what;
			int channel;
			double weight;
			bool invert;
		};
		const Case cases[] = { { "Luma, red only  ", 0, 0.2126, false },
			                   { "Luma, green only", 1, 0.7152, false },
			                   { "Luma, blue only ", 2, 0.0722, false },
			                   { "Red, inverted   ", 0, 1.0, true } };
		for( const Case& c : cases )
		{
			Baseline b;
			b.source     = c.invert ? 1.0f : 0.0f;
			b.invert     = c.invert ? 1.0f : 0.0f;
			b.contours   = 0.0f;
			b.seaLevel   = 0.03f;
			b.shoreWidth = 0.5f;//3 px
			b.water[ 0 ] = b.water[ 1 ] = b.water[ 2 ] = 1.0f;
			const double S  = static_cast< float >( stated::seaLevel( b.seaLevel, stated::scale( 0.5 ) ) );
			const double ws = stated::shoreWidth( b.shoreWidth );
			const double g  = 1.0 / 512.0;//elevation per pixel
			const double xs = std::floor( 0.5 * width ) + 0.37;
			//Elevation e( x ) = S + g ( x - xs ); the channel that makes it.
			auto channel = [ & ]( int x ) {
				const double e = S + g * ( x - xs );
				return c.invert ? 1.0 - e : e / c.weight;
			};
			std::vector< float > img( static_cast< size_t >( width ) * height * 4, 0.0f );
			for( int r = 0; r < height; ++r )
				for( int x = 0; x < width; ++x )
				{
					float* px = img.data() + ( static_cast< size_t >( r ) * width + x ) * 4;
					px[ c.channel ] = static_cast< float >( channel( x ) );
					px[ 3 ]         = 1.0f;
				}
			std::vector< float > out;
			if( !renderTerrain( width, height, b, perturb, img, out ) )
				return failures + 1;
			const std::vector< Run > runs = runsOf( inkRow( out, width, height / 2, 0, 0.6 ) );
			//Only the stroke's pixels and their neighbours can move it, and
			//their elevation is within ws + 4 px of S. The dot product rounds
			//each of its three terms and its sum: four ulps of that
			//elevation, over the slope, on top of the rest.
			const double hLocal = S + g * ( ws + 4.0 );
			const double eps    = distanceEps( hLocal, g, 0.5 * ws + 1.0 ) + 4.0 * ulpf( 1.0 ) / 0.6 + 4.0 * ulpf( hLocal ) / g;
			const double tol = latticeCentroidBound( ws ) + floatCentroidBound( ws, eps );
			const bool one   = runs.size() == 1;
			const double off = one ? runs[ 0 ].centroid - xs : 1e9;
			failures += report( one && std::fabs( off ) <= tol, quiet, "sea: Height Source %s: the shoreline %+.2e px from where weight %.4f puts it (tol %.2e)",
			                    c.what, off, c.weight, tol );
		}
	}
	return failures;
}

//---------------------------------------------------------------------------
// --index
//
// A ramp at 10 px a contour, index strokes 3 px against 1.2: the heavy
// strokes are exactly the levels k = 0 mod N, for N = 2, 3, 5 and 10, and
// nothing else is heavy. Classified by each stroke's mass against the
// midpoint of the two widths, which on a straight ramp are exact. Integer
// counts, no tolerance.
//---------------------------------------------------------------------------
int runIndex( int width, int height, int perturb = 0, bool quiet = false )
{
	int failures = 0;
	for( const int every : { 2, 3, 5, 10 } )
	{
		Baseline b;
		b.indexEvery = static_cast< float >( every );
		b.indexWidth = 0.5f;//3 px
		const double I  = stated::interval( b.interval );
		const double w  = stated::lineWidth( b.lineWidth );
		const double wi = stated::indexWidth( b.indexWidth );
		const double s  = 10.0;
		const double g  = I / s;
		const double x0 = 4.3;//level k = 1 at x0
		std::vector< float > img = terrain( width, height, [ & ]( int x, int ) { return I + g * ( x - x0 ); } );
		std::vector< float > out;
		if( !renderTerrain( width, height, b, perturb, img, out ) )
			return failures + 1;
		std::set< int > heavy, stated;
		int strokes = 0, expectedStrokes = 0;
		for( const Run& r : runsOf( inkRow( out, width, height / 2 ) ) )
		{
			if( r.first <= 1 || r.last >= width - 2 )
				continue;
			const int k = 1 + static_cast< int >( std::lround( ( r.centroid - x0 ) / s ) );
			++strokes;
			if( r.mass > 0.5 * ( w + wi ) )
				heavy.insert( k );
		}
		//A stroke of width wk puts ink on pixel x iff | x - xk | < ( wk + 1 ) / 2.
		//One whose reach includes the first two or last two columns is not
		//counted on either side: the edge column's slope is one-sided.
		for( int k = 1;; ++k )
		{
			const double xk = x0 + ( k - 1 ) * s;
			const double wk = k % every == 0 ? wi : w;
			if( xk > width - 1 )
				break;
			if( xk - 1.0 < 0.5 * ( wk + 1.0 ) || ( width - 2 ) - xk < 0.5 * ( wk + 1.0 ) )
				continue;
			++expectedStrokes;
			if( k % every == 0 )
				stated.insert( k );
		}
		failures += report( heavy == stated && strokes == expectedStrokes && !stated.empty(), quiet,
		                    "index: every %2d: %zu heavy of %d strokes, stated %zu of %d, the same levels: %s", every, heavy.size(), strokes,
		                    stated.size(), expectedStrokes, heavy == stated ? "yes" : "NO" );
	}
	return failures;
}

//---------------------------------------------------------------------------
// --flat
//
// The guard, proved. The left of the frame is a plateau lying EXACTLY on a
// contour level (h = 8 I) with a noise floor on it; every zero-crossing of
// the noise is an isoline of the model. The right is a ramp, so the frame
// is not simply blank. At the default Smooth the noise's amplitude a is
// chosen so that the smoothed gradient provably stays under the guard:
//
//     |d/dx ( G * n )| <= a * sum_k | w_{k+1} - w_{k-1} | / 2   per axis
//
// (the central difference of the blurred noise, each sample at most a; the
// y pass has unit gain), times sqrt 2 for the length -- with w the stated
// Gaussian. With that below the guard slope, the claim is exact: NO ink
// anywhere on the plateau. Without the guard the same plateau is a
// labyrinth, which is the negative control.
//
// A stronger noise floor (two code values) is also rendered and its ink
// reported, for the record: the guard bounds the width of what it lets
// through, it does not promise a blank page on any noise.
//---------------------------------------------------------------------------
/// A PCG output mix, exact in 32 bits: the same noise on every machine.
uint32_t hashInt( uint32_t v )
{
	uint32_t state = v * 747796405u + 2891336453u;
	uint32_t word  = ( ( state >> ( ( state >> 28u ) + 4u ) ) ^ state ) * 277803737u;
	return ( word >> 22u ) ^ word;
}

double noiseAt( int x, int y )
{
	return static_cast< double >( hashInt( static_cast< uint32_t >( x ) * 7919u + static_cast< uint32_t >( y ) * 104729u + 17u ) )
	           / 4294967295.0 * 2.0
	       - 1.0;
}

int runFlat( int width, int height, int perturb = 0, bool quiet = false )
{
	int failures = 0;
	Baseline b;
	b.smooth = 0.35f;
	const double I     = stated::interval( b.interval );
	const double sigma = stated::sigma( b.smooth );
	const std::vector< double > wts = statedWeights( sigma );
	const int radius   = static_cast< int >( wts.size() ) - 1;
	double tv          = 0.0;
	for( int k = -radius - 1; k <= radius + 1; ++k )
	{
		auto at = [ & ]( int j ) { return std::abs( j ) <= radius ? wts[ static_cast< size_t >( std::abs( j ) ) ] : 0.0; };
		tv += std::fabs( at( k + 1 ) - at( k - 1 ) );
	}
	const double guard = stated::guardSlope( stated::scale( 0.5 ), sigma );
	const double level = 8.0 * I;
	const int edge     = width / 2;
	const int keep     = radius + 2;//the plateau's interior, clear of the ramp's blur

	for( const double codeValues : { 2.0, 0.1 } )
	{
		const double a     = codeValues / 255.0;
		const double bound = a * 0.5 * tv * std::sqrt( 2.0 );
		std::vector< float > img = terrain( width, height, [ & ]( int x, int y ) {
			if( x < edge )
				return level + a * noiseAt( x, y );
			return level + ( x - edge ) * I / 12.0;
		} );
		std::vector< float > out;
		if( !renderTerrain( width, height, b, perturb, img, out ) )
			return failures + 1;
		double ink = 0.0;
		int area   = 0;
		for( int r = keep; r < height - keep; ++r )
			for( int x = keep; x < edge - keep; ++x )
			{
				ink += 1.0 - out[ ( static_cast< size_t >( r ) * width + x ) * 4 ];
				++area;
			}
		const size_t rampRuns = runsOf( inkRow( out, width, height / 2 ) ).size();
		if( codeValues < 1.0 )
			failures += report( bound < guard && ink == 0.0 && rampRuns >= 3, quiet,
			                    "flat: a plateau ON a level, noise +-%.1f code values (gradient <= %.2e, guard %.2e): ink %.3g over %d px; the ramp beside it draws %zu",
			                    codeValues, bound, guard, ink, area, rampRuns );
		else if( !quiet )
			std::printf( "flat: for the record, noise +-%.1f code values (gradient up to %.2e, over the guard): ink %.1f px-equivalents, %.3f%% of the plateau\n",
			             codeValues, bound, ink, 100.0 * ink / std::max( area, 1 ) );
	}
	return failures;
}

//---------------------------------------------------------------------------
// --audio
//
// The sea rising, read out of the picture: a ramp from 0 to 1 west to east,
// water black, sea level 0.2, Audio Rise 1, so the waterline's column is the
// effective sea level to within one column of ramp (1 / W of elevation --
// the lattice, and the whole tolerance).
//
//   primed      Onset, a loud constant spectrum from frame 0: the sea never
//               moves. An unprimed detector floods on frame 0.
//   onset       silence, then a step to loud at frame 30: the drive
//               saturates (an onset of more than a quarter of full scale
//               times the stated gain of 4), so the sea stands at 0.2 + 0.5
//               on that frame, then drains, monotonically, to within 0.05
//               of the base after one second (e^-1/0.3 = 0.036 of the rise).
//   level       Level, constant spectra v: the sea at 0.2 + 0.5 sqrt( v ).
//   band        loud bass bins only: Bass raises the sea, Treble does not.
//   scrub       loud and steady, then the clock jumps back 5 s: re-primed,
//               the sea does not move.
//---------------------------------------------------------------------------
int waterlineColumns( const std::vector< float >& out, int width, int row )
{
	int n = 0;
	for( int x = 0; x < width; ++x )
		n += out[ ( static_cast< size_t >( row ) * width + x ) * 4 ] == 0.0f ? 1 : 0;
	return n;
}

int runAudio( int width, int height, int perturb = 0, bool quiet = false )
{
	int failures = 0;
	const double base = 0.2;
	auto ramp         = [ & ]( int x, int ) { return static_cast< double >( x ) / width; };
	const std::vector< float > img = terrain( width, height, ramp );
	const double cell = 1.0 / width;
	//The elevation the waterline says: n columns are water, so the sea is in
	//( h( n - 1 ), h( n ) ]; its midpoint is within half a cell.
	auto seaOf = [ & ]( int n ) { return ( n - 0.5 ) / width; };

	auto configure = [ & ]( Session& s, float mode, float band ) {
		Baseline b;
		b.contours  = 0.0f;
		b.seaLevel  = static_cast< float >( base );
		b.audioRise = 1.0f;
		b.audioMode = mode;
		b.audioBand = band;
		b.water[ 2 ] = 0.0f;
		apply( s.plugin, b );
		s.plugin.SetPerturbForTest( perturb );
	};
	std::vector< float > loud( 64, 0.64f ), silent( 64, 0.0f ), bass( 64, 0.0f );
	for( int i = 0; i < 8; ++i )
		bass[ static_cast< size_t >( i ) ] = 0.64f;

	//primed
	{
		Session s;
		configure( s, 1.0f, 0.0f );
		if( !s.begin( width, height ) )
			return failures + 1;
		s.spectrum( loud );
		double worst = 0.0;
		for( int f = 0; f < 60; ++f )
		{
			s.render( f, img );
			worst = std::max( worst, std::fabs( seaOf( waterlineColumns( s.readBackFloat(), width, height / 2 ) ) - base ) );
		}
		s.end();
		failures += report( worst <= cell, quiet, "audio: Onset, loud from the first frame: the sea stays at %.2f to %.2e over 60 frames (tol one column, %.2e)",
		                    base, worst, cell );
	}
	//onset
	{
		Session s;
		configure( s, 1.0f, 0.0f );
		if( !s.begin( width, height ) )
			return failures + 1;
		double at30 = 0.0, at90 = 0.0, before = 0.0, prev = 1e9;
		bool monotone = true;
		for( int f = 0; f <= 90; ++f )
		{
			s.spectrum( f < 30 ? silent : loud );
			s.render( f, img );
			const double sea = seaOf( waterlineColumns( s.readBackFloat(), width, height / 2 ) );
			if( f == 29 )
				before = sea;
			if( f == 30 )
				at30 = sea;
			if( f >= 30 )
			{
				monotone = monotone && sea <= prev + 1e-12;
				prev     = sea;
			}
			at90 = sea;
		}
		s.end();
		const double peak = base + stated::kRiseRange;
		//The surge holds while four times the rise above the baseline is at
		//least 1: t_h = tau_b ln( 4 x ), x = 0.8. Then it releases with tau_r.
		const double hold  = stated::kBaselineTime * std::log( 4.0 * 0.8 );
		const double drain = stated::kRiseRange * std::exp( -( 1.0 - hold ) / stated::kOnsetRelease );
		failures += report( std::fabs( before - base ) <= cell && std::fabs( at30 - peak ) <= cell && monotone && at90 - base <= drain + cell, quiet,
		                    "audio: Onset, a step at frame 30: %.3f before, %.3f on it (stated %.3f), draining monotonically to %.4f a second later (stated <= %.4f)",
		                    before, at30, peak, at90, base + drain );
	}
	//level
	for( const float v : { 0.04f, 0.25f, 0.64f } )
	{
		Session s;
		configure( s, 0.0f, 0.0f );
		if( !s.begin( width, height ) )
			return failures + 1;
		s.spectrum( std::vector< float >( 64, v ) );
		double sea = 0.0;
		for( int f = 0; f < 3; ++f )
		{
			s.render( f, img );
			sea = seaOf( waterlineColumns( s.readBackFloat(), width, height / 2 ) );
		}
		s.end();
		const double stated = base + stated::kRiseRange * std::sqrt( static_cast< double >( v ) );
		failures += report( std::fabs( sea - stated ) <= cell, quiet, "audio: Level, every bin %.2f: the sea at %.4f, stated %.4f (tol %.2e)", v, sea, stated, cell );
	}
	//band
	{
		double seaBass = 0.0, seaTreble = 0.0;
		for( const float band : { 1.0f, 3.0f } )
		{
			Session s;
			configure( s, 0.0f, band );
			if( !s.begin( width, height ) )
				return failures + 1;
			s.spectrum( bass );
			s.render( 0, img );
			( band == 1.0f ? seaBass : seaTreble ) = seaOf( waterlineColumns( s.readBackFloat(), width, height / 2 ) );
			s.end();
		}
		failures += report( std::fabs( seaBass - ( base + 0.4 ) ) <= cell && std::fabs( seaTreble - base ) <= cell, quiet,
		                    "audio: bass bins only: Bass band raises the sea to %.4f (stated %.4f), Treble leaves it at %.4f", seaBass, base + 0.4, seaTreble );
	}
	//scrub
	{
		Session s;
		configure( s, 1.0f, 0.0f );
		if( !s.begin( width, height ) )
			return failures + 1;
		s.spectrum( loud );
		double worst = 0.0;
		for( int f = 0; f < 40; ++f )
		{
			s.upload( img );
			s.renderAtTime( f < 20 ? 10.0 + f / 60.0 : 5.0 + f / 60.0 );
			worst = std::max( worst, std::fabs( seaOf( waterlineColumns( s.readBackFloat(), width, height / 2 ) ) - base ) );
		}
		s.end();
		failures += report( worst <= cell, quiet, "audio: Onset, loud and steady across a scrub back 5 s: the sea stays within %.2e (tol %.2e)", worst, cell );
	}
	return failures;
}

//---------------------------------------------------------------------------
// --resize
//
// The same instance handed a differently sized clip mid-run, as a host does:
//   - the audio drive is carried through it (Onset, loud and steady: the sea
//     never moves);
//   - the elevation the first frame after it drew from is a fresh instance's:
//     the new size, and every texel within the blur's rounding of it. A
//     buffer of the old size, or one reallocated and read before it was
//     written, is wrong by the terrain itself, not by an ulp; and
//   - the first frame after it is a fresh instance's render of the same
//     picture at the new size, with Smooth on, to within the freedom GLSL
//     leaves the map's arithmetic, wherever the two drew from the same
//     elevation.
//
// This check first demanded every value of the two frames equal, and CI's
// macOS job failed it on about half its runs, by 10,331 to 10,352 of 261,664
// values. That is the renderer, not the plugin. A GitHub macOS runner is a VM
// with no accelerated OpenGL, so its context is Apple's software renderer
// (`--software` here), and on it, on macOS 26.4.1 and in a macOS 26.5 VM:
//   - every elevation buffer was bit-identical to a fresh instance's in 300
//     runs out of 300;
//   - the frames differed anyway in 239 of those 300, by at most 2^-24, in
//     up to 10,358 values, all in the map's colour arithmetic; and
//   - one program, drawing identical input with identical uniforms frame
//     after frame, changed its output by those same bits between frames 34
//     and 35 of a run, with nothing changed by the plugin or the harness.
// The resized instance and the fresh one are two compiles of the shaders, and
// GLSL 4.10 (4.6.1) does not promise two compiles the same bits; this
// renderer does not even keep one program's. The dev Mac's GPU gave 0
// differences in 300 runs, which is why nothing caught it here.
//
// The elevation's tolerance: a blur pass is a sum of 2R + 1 non-negative
// taps, each a weight times an elevation, the weights summing to 1. In any
// order, fused or not, it rounds at most 2R + 1 products and 2R sums, and
// each rounding moves the result by at most half an ulp of hmax (a pair of
// taps summed before its weight is up to 2 hmax, but the weight is at most
// 1/2): ( 2R + 1 ) ulp a pass. The second carries the first's through
// weights summing to 1, so 2 ( 2R + 1 ) a render, and 4 ( 2R + 1 ) between
// two. The height pass multiplies by 1 and is exact.
//
// The picture's tolerance, for a pixel whose five elevation reads are
// identical in both. GLSL 4.10 (4.7.1) rounds + - * and comparisons
// correctly, so a single one of them gives identical results from identical
// operands; what two compiles may do differently is a / b (2.5 ulp),
// inversesqrt (2 ulp), what inherits from those (length, normalize,
// smoothstep), whether a * b + c is fused (every mix), and, with no
// `precise`, the order of a chain -- every rounding is counted below, so
// the order does not matter. In e = 2^-24, an ulp being at most 2e of the
// value, between two renders:
//   slope    length( g ): the span's division into g 10e, then the dot,
//            inversesqrt and the reciprocal, 10e each render: 30e relative
//   d        | h - L | / across: h - L is correctly rounded and k I exact
//            (I = 1/16), so only the division adds, 10e: 40e relative. A
//            stroke's coverage is 1-Lipschitz in d and blank beyond hw + 1/2:
//            40e ( hw + 1/2 ), plus 12e for d -+ 1/2 and their difference
//   fade     smoothstep( G, 2G, slope ): the slope's 30e of at most 2G is 60e
//            of t, 12e more for t's own subtraction and division, times the
//            cubic's steepest 1.5, plus 8e for the cubic: 116e
//   hs       Z g is 12e relative off, |d hs / d( Z g )| <= sqrt 2, plus 40e
//            for normalize and the dot
//   colour   three mixes, 6e each; every colour here is in 0..1, so each
//            coverage moves the colour by at most its own error
// At a level's midpoint two renders may round h / I to neighbouring levels.
// Both are blank there as long as ( I / 2 ) / slope stays beyond the stroke's
// reach -- a precondition on the steepest ground, checked, with a thousandth
// to spare for that rounding. Which level is the index can differ too (its
// test divides by N), so the index and plain lines must be the same float
// width, as the baseline's are -- also checked. Water is h < S, a
// comparison: identical h, identical classification.
//---------------------------------------------------------------------------
std::vector< float > hills( int width, int height )
{
	return terrain( width, height, [ & ]( int x, int y ) {
		const double u = static_cast< double >( x ) / width, v = static_cast< double >( y ) / height;
		return 0.5 + 0.3 * std::sin( 7.0 * u + 2.0 * v ) * std::cos( 5.0 * v - u ) + 0.1 * u;
	} );
}

int runResize( int width, int height, int perturb = 0, bool quiet = false )
{
	int failures = 0;
	Baseline b;
	b.smooth     = 0.35f;
	b.seaLevel   = 0.4f;
	b.audioRise  = 1.0f;
	b.audioMode  = 1.0f;
	b.shoreWidth = 0.3f;
	b.hillshade  = 0.5f;
	std::vector< float > loud( 64, 0.64f );
	const int w2 = width * 3 / 2 + 1, h2 = height * 3 / 4 + 1;

	Session s;
	apply( s.plugin, b );
	s.plugin.SetPerturbForTest( perturb );
	if( !s.begin( width, height ) )
		return 1;
	s.spectrum( loud );
	const std::vector< float > first = hills( width, height );
	float worstDrive                 = 0.0f;
	for( int f = 0; f < 20; ++f )
	{
		s.render( f, first );
		worstDrive = std::max( worstDrive, s.plugin.DriveForTest() );
	}
	s.resize( w2, h2 );
	const std::vector< float > second = hills( w2, h2 );
	std::vector< float > after, afterGround;
	int aw = 0, ah = 0;
	for( int f = 20; f < 40; ++f )
	{
		s.render( f, second );
		if( f == 20 )
		{
			after       = s.readBackFloat();
			afterGround = s.plugin.ElevationForTest( aw, ah );
		}
		worstDrive = std::max( worstDrive, s.plugin.DriveForTest() );
	}
	s.end();

	Session fresh;
	apply( fresh.plugin, b );
	if( !fresh.begin( w2, h2 ) )
		return 1;
	fresh.spectrum( loud );
	fresh.render( 0, second );
	const std::vector< float > expect = fresh.readBackFloat();
	int ew = 0, eh = 0;
	const std::vector< float > expectGround = fresh.plugin.ElevationForTest( ew, eh );
	fresh.end();

	failures += report( worstDrive == 0.0f, quiet, "resize: %dx%d -> %dx%d mid-run, Onset loud and steady: the drive stays %.3g", width, height, w2, h2,
	                    static_cast< double >( worstDrive ) );

	//--- the elevation.
	const double sigma = stated::sigma( b.smooth );
	const int R        = static_cast< int >( statedWeights( sigma ).size() ) - 1;
	double hmax        = 0.0;
	for( size_t i = 0; i < second.size(); i += 4 )
		hmax = std::max( hmax, stated::scale( b.heightScale ) * second[ i ] );
	const double groundTol = R > 0 ? 4.0 * ( 2 * R + 1 ) * ulpf( hmax ) : 0.0;
	const bool sameSize    = aw == ew && ah == eh && ew == w2 && eh == h2;
	std::vector< char > moved( static_cast< size_t >( w2 ) * h2, 0 );
	size_t texelsMoved = 0;
	double worstGround = 0.0;
	if( sameSize )
		for( size_t i = 0; i < expectGround.size(); ++i )
			if( afterGround[ i ] != expectGround[ i ] )
			{
				moved[ i ] = 1;
				++texelsMoved;
				worstGround = std::max( worstGround, std::fabs( static_cast< double >( afterGround[ i ] ) - expectGround[ i ] ) );
			}
	if( sameSize )
		failures += report( worstGround <= groundTol, quiet,
		                    "resize: the elevation the first frame after it drew from, against a fresh instance's at %dx%d: %zu of %zu texels differ, the worst by %.2e (tol %.2e)",
		                    ew, eh, texelsMoved, expectGround.size(), worstGround, groundTol );
	else
		failures += report( false, quiet, "resize: the elevation the first frame after it drew from is %dx%d, a fresh instance's %dx%d", aw, ah, ew, eh );

	//--- the picture, where both drew from the same elevation. The steepest
	//ground, by the map's own difference: central, one-sided on the edges.
	auto at      = [ & ]( int x, int y ) { return static_cast< double >( expectGround[ static_cast< size_t >( y ) * ew + x ] ); };
	double steep = 0.0;
	for( int y = 0; y < eh; ++y )
		for( int x = 0; x < ew; ++x )
		{
			const int x0 = std::max( x - 1, 0 ), x1 = std::min( x + 1, ew - 1 ), y0 = std::max( y - 1, 0 ), y1 = std::min( y + 1, eh - 1 );
			const double gx = ( at( x1, y ) - at( x0, y ) ) / std::max( x1 - x0, 1 );
			const double gy = ( at( x, y1 ) - at( x, y0 ) ) / std::max( y1 - y0, 1 );
			steep           = std::max( steep, std::sqrt( gx * gx + gy * gy ) );
		}
	const double e       = std::ldexp( 1.0, -24 );
	const double I       = stated::interval( b.interval );
	const double guard   = stated::guardSlope( stated::scale( b.heightScale ), sigma );
	const double hwLine  = 0.5 * std::max( stated::lineWidth( b.lineWidth ), stated::indexWidth( b.indexWidth ) );
	const double hwShore = 0.5 * stated::shoreWidth( b.shoreWidth );
	const double zg      = stated::zFactor( b.zFactor ) * h2 * steep;
	auto coverage        = [ & ]( double hw ) { return 116.0 * e + ( 40.0 * e * ( hw + 0.5 ) + 12.0 * e ) + 2.0 * e; };
	const double tol     = b.hillshade * ( 17.0 * zg + 40.0 ) * e + coverage( hwLine ) + coverage( hwShore ) + 3.0 * 6.0 * e;
	const bool blank     = std::max( steep, guard ) * ( hwLine + 0.5 ) <= 0.5 * I * ( 1.0 - 1e-3 );
	const bool oneWidth  = static_cast< float >( 0.5 * stated::lineWidth( b.lineWidth ) ) == static_cast< float >( 0.5 * stated::indexWidth( b.indexWidth ) );

	size_t pixels = 0, differ = 0;
	double worst  = 0.0;
	for( int r = 0; r < h2; ++r )
		for( int x = 0; x < w2; ++x )
		{
			//The output is top row first, the elevation bottom row first.
			const int y = h2 - 1 - r;
			if( sameSize
			    && ( moved[ static_cast< size_t >( y ) * w2 + x ] || moved[ static_cast< size_t >( y ) * w2 + std::max( x - 1, 0 ) ]
			         || moved[ static_cast< size_t >( y ) * w2 + std::min( x + 1, w2 - 1 ) ]
			         || moved[ static_cast< size_t >( std::max( y - 1, 0 ) ) * w2 + x ]
			         || moved[ static_cast< size_t >( std::min( y + 1, h2 - 1 ) ) * w2 + x ] ) )
				continue;
			++pixels;
			for( int c = 0; c < 4; ++c )
			{
				const size_t i = ( static_cast< size_t >( r ) * w2 + x ) * 4 + c;
				if( i >= after.size() || i >= expect.size() )
					continue;
				differ += after[ i ] != expect[ i ] ? 1 : 0;
				worst = std::max( worst, std::fabs( static_cast< double >( after[ i ] ) - expect[ i ] ) );
			}
		}
	//With the elevations' sizes apart there is no telling which pixels drew
	//from the same ground, so every pixel is held to the tolerance.
	failures += report( blank && oneWidth && worst <= tol && after.size() == expect.size(), quiet,
	                    "resize: the first frame after it against a fresh instance at %dx%d, over the %zu of %zu pixels %s: %zu of %zu values differ, the worst by %.2e (tol %.2e; the steepest ground, %.4f per px, %s)",
	                    w2, h2, pixels, static_cast< size_t >( w2 ) * h2, sameSize ? "drawn from the same elevation" : "(the elevations' sizes differ)", differ,
	                    pixels * 4, worst, tol, steep,
	                    !oneWidth ? "but index and plain lines differ in width"
	                    : blank   ? "keeps every level's midpoint blank"
	                              : "is too steep to keep a level's midpoint blank" );
	return failures;
}

//---------------------------------------------------------------------------
// Offline: no GL.
//---------------------------------------------------------------------------
int runControls( bool quiet = false )
{
	using namespace contour::controls;
	int failures = 0;
	double worst = 0.0;
	for( int i = 0; i <= 20; ++i )
	{
		const float p = static_cast< float >( i ) / 20.0f;
		const double q = static_cast< double >( p );
		const double pairs[][ 2 ] = {
			{ HeightScaleFromParam( p ), stated::scale( q ) },       { SmoothSigmaFromParam( p ), stated::sigma( q ) },
			{ IntervalFromParam( p ), stated::interval( q ) },       { LineWidthFromParam( p ), stated::lineWidth( q ) },
			{ IndexWidthFromParam( p ), stated::indexWidth( q ) },   { ShoreWidthFromParam( p ), stated::shoreWidth( q ) },
			{ AzimuthDegreesFromParam( p ), stated::azimuth( q ) }, { AltitudeDegreesFromParam( p ), stated::altitude( q ) },
			{ ZFactorFromParam( p ), stated::zFactor( q ) },         { SeaLevelFromParam( p, 1.5 ), stated::seaLevel( q, 1.5 ) },
		};
		for( const auto& pr : pairs )
			worst = std::max( worst, std::fabs( pr[ 0 ] - pr[ 1 ] ) / std::max( 1.0, std::fabs( pr[ 1 ] ) ) );
	}
	failures += report( worst <= 1e-12, quiet, "controls: ten mappings at 21 points each against the README's statement: worst relative %.1e", worst );
	double guardWorst = 0.0;
	for( const double sg : { 0.0, 0.5, 1.0, 1.96, 7.3, 16.0 } )
		for( const double sc : { 0.25, 1.0, 2.0 } )
			guardWorst = std::max( guardWorst, std::fabs( GuardSlope( sc, sg ) - stated::guardSlope( sc, sg ) ) / stated::guardSlope( sc, sg ) );
	failures += report( guardWorst <= 1e-15 && kAudioRiseRange == stated::kRiseRange, quiet,
	                    "controls: the guard is one code value over 8 px, over max( 1, sigma ) (worst relative %.1e); the rise half the range", guardWorst );
	//The defaults an operator meets.
	Contour plugin;
	const double az  = AzimuthDegreesFromParam( plugin.GetFloatParameter( Contour::PT_AZIMUTH ) );
	const double alt = AltitudeDegreesFromParam( plugin.GetFloatParameter( Contour::PT_ALTITUDE ) );
	const double z   = ZFactorFromParam( plugin.GetFloatParameter( Contour::PT_Z_FACTOR ) );
	failures += report( az == 315.0 && alt == 45.0 && z == 1.0, quiet, "controls: default light %.1f at %.1f, Z Factor %.3f (spec: 315 and 45)", az, alt, z );
	return failures;
}

int runDetector( int perturb = 0, bool quiet = false )
{
	using contour::SeaDrive;
	int failures = 0;
	std::vector< float > loud( 64, 0.64f ), silent( 64, 0.0f );
	const int onset = contour::controls::kAudioOnset, level = contour::controls::kAudioLevel;

	{
		SeaDrive d;
		float worst = 0.0f;
		for( int f = 0; f < 120; ++f )
			worst = std::max( worst, d.Update( loud.data(), 64, 0, onset, f / 60.0, false, perturb ) );
		failures += report( worst == 0.0f, quiet, "detector: Onset, loud from the first frame: drive %.3g over two seconds (primed)", static_cast< double >( worst ) );
	}
	{
		//A step from silence saturates the envelope; well after it, when the
		//onset term has died, successive frames fall by e^( -dt / tau_r ):
		//the release is measured from the output, not assumed.
		SeaDrive d;
		double peak = 0.0, v90 = 0.0, v91 = 0.0;
		for( int f = 0; f <= 91; ++f )
		{
			const double v = d.Update( f < 30 ? silent.data() : loud.data(), 64, 0, onset, f / 60.0, false, perturb );
			if( f == 30 )
				peak = v;
			if( f == 90 )
				v90 = v;
			if( f == 91 )
				v91 = v;
		}
		const double lr  = std::log( v91 / v90 );
		const double tau = -( 1.0 / 60.0 ) / lr;
		//The drive is handed out as a float: each value is off by half an
		//ulp, their ratio by one ulp relative, so tau by tau 2^-23 / |ln r|.
		const double tauTol = stated::kOnsetRelease * std::ldexp( 1.0, -23 ) / std::fabs( lr );
		failures += report( peak == 1.0 && std::fabs( tau - stated::kOnsetRelease ) <= tauTol, quiet,
		                    "detector: Onset, a step from silence: saturates to %.3f; a second later it releases with tau %.9f s (stated %.3f)", peak,
		                    tau, stated::kOnsetRelease );
	}
	{
		SeaDrive d;
		double at = 0.0;
		for( int f = 0; f <= 45; ++f )
			at = d.Update( f < 30 ? loud.data() : silent.data(), 64, 0, level, f / 60.0, false, perturb );
		const double x      = std::sqrt( static_cast< double >( 0.64f ) );
		//Frames 30..45 are sixteen silent frames, each releasing by e^( -dt / tau ).
		const double stated = x * std::exp( -( 16.0 / 60.0 ) / stated::kLevelRelease );
		failures += report( std::fabs( at - stated ) <= 1e-6, quiet, "detector: Level, loud then sixteen silent frames: %.6f (stated 0.8 e^-16/15 = %.6f)", at, stated );
	}
	{
		SeaDrive d;
		double worst = 0.0;
		for( int f = 0; f < 60; ++f )
			worst = std::max< double >( worst, d.Update( loud.data(), 64, 0, onset, f < 30 ? 50.0 + f / 60.0 : 2.0 + f / 60.0, f == 30, perturb ) );
		failures += report( worst == 0.0, quiet, "detector: Onset across a jump (re-primed): drive %.3g", worst );
	}
	{
		//A dt of zero is a frame with no release, not a snap.
		SeaDrive d;
		d.Update( loud.data(), 64, 0, level, 1.0, false, perturb );
		double v = 0.0;
		for( int i = 0; i < 5; ++i )
			v = d.Update( silent.data(), 64, 0, level, 1.0, false, perturb );
		const double x = std::sqrt( static_cast< double >( 0.64f ) );
		failures += report( std::fabs( v - x ) <= 1e-7, quiet, "detector: Level, five frames at the same instant after loud: %.7f, unmoved (%.7f)", v, x );
	}
	return failures;
}

int runClock( int perturb = 0, bool quiet = false )
{
	using contour::Clock;
	using contour::SeaDrive;
	int failures = 0;
	Clock seconds, millis;
	seconds.SetScaleForTest( 1.0 );
	millis.SetScaleForTest( 0.001 );
	millis.SetFloatForTest( ( perturb & pb::kClockFloat ) != 0 );
	SeaDrive a, b;
	const double origin = 499000000.0 + 6.0 * 86400.0 * 1000.0;//ms: Resolume's measured clock, plus six days
	double worst        = 0.0;
	std::vector< float > bins( 64 );
	for( int k = 0; k < 3000; ++k )
	{
		const float v = 0.3f + 0.3f * static_cast< float >( std::sin( k * 0.37 ) ) * ( ( k / 23 ) % 2 == 0 ? 1.0f : 0.2f );
		std::fill( bins.begin(), bins.end(), v * v );
		seconds.Update( k / 60.0 );
		millis.Update( origin + k * 1000.0 / 60.0 );
		const double da = a.Update( bins.data(), 64, 0, contour::controls::kAudioOnset, seconds.Now(), seconds.Jumped(), 0 );
		const double db = b.Update( bins.data(), 64, 0, contour::controls::kAudioOnset, millis.Now(), millis.Jumped(), 0 );
		worst           = std::max( worst, std::fabs( da - db ) );
	}
	//A double at 1.02e9 s resolves 1.2e-7 s, so each frame's dt is off by
	//at most 2.4e-7 s, moving each release factor by 2.4e-7 / tau_min =
	//2.4e-6 relative; compounded over the stimulus's longest run (23 frames,
	//and the envelope's releases chain across a few) that stays under 3e-4.
	//A float clock at that origin resolves 64 s.
	failures += report( worst <= 1e-3, quiet, "clock: a six-day millisecond clock and a fresh seconds clock drive the sea alike over 3000 frames: worst %.2e (tol 1e-3)",
	                    worst );

	//Resolume's way: the unit NOT declared but voted in against the wall
	//clock -- stated here, one 60th of a second of it a frame -- with the
	//host's milliseconds at an origin of their own. The clock runs on the
	//wall until the vote settles (frame 4), then on the host's time, and the
	//frame it changes over must step by one frame like every other. Two
	//origins: a quarter of a second ahead of the wall clock, where v0.1.0
	//took the step ACROSS the two clocks, 0.267 s, as a frame; and Resolume's
	//measured ~499 million ms, where it called the change-over a jump and
	//re-primed the detector. The music hits two frames before the vote
	//settles, so the change-over falls in the surge, and the sea must be
	//driven as a declared seconds clock drives it: the voted clock reads the
	//same instants to a double's rounding at 5e5 s, ~1e-10 s, so 1e-6 is
	//all float.
	for( const double ahead : { 0.25, 499000.0 } )
	{
		Clock voted, declared;
		declared.SetScaleForTest( 1.0 );
		SeaDrive va, da;
		const double wall0 = 3.0;//the wall clock's origin: whenever the process started
		const double frame = 1.0 / 60.0;
		double worstStep = 0.0, worstDrive = 0.0, last = 0.0, step4 = 0.0;
		int jumps = 0;
		std::vector< float > silent( 64, 0.0f ), loud( 64, 0.64f );
		for( int k = 0; k < 120; ++k )
		{
			const double wall = wall0 + k * frame;
			voted.SetWallForTest( wall );
			voted.Update( ( wall + ahead ) * 1000.0 );
			declared.Update( k * frame );
			if( k > 0 )
			{
				worstStep = std::max( worstStep, std::fabs( voted.Now() - last - frame ) );
				if( k == 4 )
					step4 = voted.Now() - last;
			}
			last = voted.Now();
			jumps += voted.Jumped() ? 1 : 0;
			const float* bins = k < 2 ? silent.data() : loud.data();
			const double a    = va.Update( bins, 64, 0, contour::controls::kAudioOnset, voted.Now(), voted.Jumped(), 0 );
			const double b    = da.Update( bins, 64, 0, contour::controls::kAudioOnset, declared.Now(), declared.Jumped(), 0 );
			worstDrive        = std::max( worstDrive, std::fabs( a - b ) );
		}
		failures += report( voted.ClockScale() == 0.001 && worstStep <= 1e-9 && jumps == 0 && worstDrive <= 1e-6, quiet,
		                    "clock: milliseconds voted in, %g s ahead of the wall clock: unit %g, the change-over frame steps %.4f s "
		                    "(every step within %.1e of 1/60), %d jumps, the sea within %.1e of a declared clock's (tol 1e-6)",
		                    ahead, voted.ClockScale(), step4, worstStep, jumps, worstDrive );
	}
	return failures;
}

int runNames( bool quiet = false )
{
	Contour plugin;
	std::set< std::string > seen;
	int bad = 0;
	for( const NamedParameter& p : listParameters( plugin ) )
	{
		if( p.name.size() > 16 || !seen.insert( p.name ).second )
			++bad;
	}
	const std::string name = "SW Contour";
	return report( bad == 0 && name.size() <= 16, quiet, "names: %zu parameters, all unique and within 16 characters; the plugin is '%s' (%zu)",
	               seen.size(), name.c_str(), name.size() );
}

//---------------------------------------------------------------------------
// --negative: every check above can fail.
//---------------------------------------------------------------------------
struct NegativeControl
{
	const char* what;
	int failuresSeen;
};

int summariseNegatives( const std::vector< NegativeControl >& controls )
{
	int failures = 0;
	for( const NegativeControl& c : controls )
	{
		const bool ok = c.failuresSeen > 0;
		++g_checks;
		std::printf( "negative %-58s %s  %s\n", c.what, ok ? "it failed" : "it PASSED", verdict( ok ) );
		if( !ok )
		{
			++failures;
			++g_failures;
		}
	}
	std::printf( "%s\n", failures == 0 ? "negative: every perturbed model is caught" : "negative: FAILURES -- a check cannot fail" );
	return failures;
}

template< typename F >
int caught( F&& check )
{
	const int checks = g_checks, failures = g_failures;
	const int seen   = check();
	g_checks         = checks;
	g_failures       = failures;
	return seen;
}

int runNegativeOffline()
{
	return summariseNegatives( {
		{ "detector: onset baseline starts from silence", caught( [] { return runDetector( pb::kUnprimed, true ); } ) },
		{ "clock: kept in float", caught( [] { return runClock( pb::kClockFloat, true ); } ) },
	} );
}

int runNegative( int width, int height )
{
	return summariseNegatives( {
		{ "count: levels at ( k + 1/2 ) interval", caught( [ & ] { return runCount( width, height, pb::kLevelsHalfStep, true ); } ) },
		{ "count: interval 3% wide", caught( [ & ] { return runCount( width, height, pb::kIntervalDetune, true ); } ) },
		{ "spacing: interval 3% wide", caught( [ & ] { return runSpacing( width, height, pb::kIntervalDetune, true ); } ) },
		{ "spacing: levels at ( k + 1/2 ) interval", caught( [ & ] { return runSpacing( width, height, pb::kLevelsHalfStep, true ); } ) },
		{ "width: no division by |grad h| (the spec's)", caught( [ & ] { return runWidth( width, height, pb::kNoSlopeDivide, true ); } ) },
		{ "hillshade: the light from the south", caught( [ & ] { return runHillshade( width, height, pb::kLightFromSouth, true ); } ) },
		{ "hillshade: Z Factor ignored", caught( [ & ] { return runHillshade( width, height, pb::kNoZFactor, true ); } ) },
		{ "sea: water a quarter interval low", caught( [ & ] { return runSea( width, height, pb::kSeaLow, true ); } ) },
		{ "sea: shoreline half a pixel uphill", caught( [ & ] { return runSea( width, height, pb::kShoreOffset, true ); } ) },
		{ "index: index on k = -1 mod N", caught( [ & ] { return runIndex( width, height, pb::kIndexOffByOne, true ); } ) },
		{ "flat: no guard", caught( [ & ] { return runFlat( width, height, pb::kNoGuard, true ); } ) },
		{ "audio: onset detector unprimed", caught( [ & ] { return runAudio( width, height, pb::kUnprimed, true ); } ) },
		{ "resize: the detector reset, unprimed", caught( [ & ] { return runResize( width, height, pb::kDriveOnResize, true ); } ) },
		{ "resize: the old height buffers kept", caught( [ & ] { return runResize( width, height, pb::kResizeStale, true ); } ) },
	} );
}

//---------------------------------------------------------------------------
// The moving card, for --out, the sweep, the bench and a default --pipe:
// soft hills drifting over a tilted plane, a noisy patch (the generalising
// question), a hard-edged block, and a colour gradient so every Height
// Source reads different ground. It moves, and it carries a spectrum that
// pulses on the bass every half second, so the sea's audio controls live.
//---------------------------------------------------------------------------
std::vector< unsigned char > buildCard( int width, int height, int64_t frame )
{
	std::vector< unsigned char > img( static_cast< size_t >( width ) * height * 4 );
	const double t = static_cast< double >( frame ) / 60.0;
	struct Hill
	{
		double x, y, r, a;
	} const hillsAt[] = {
		{ 0.30 + 0.05 * std::sin( 0.7 * t ), 0.40, 0.22, 0.55 },
		{ 0.68, 0.55 + 0.06 * std::cos( 0.5 * t ), 0.16, 0.45 },
		{ 0.52 + 0.08 * std::cos( 0.9 * t ), 0.78, 0.10, -0.30 },
	};
	for( int y = 0; y < height; ++y )
		for( int x = 0; x < width; ++x )
		{
			const double u = ( x + 0.5 ) / width, v = ( y + 0.5 ) / height;
			double e = 0.15 + 0.25 * u;
			for( const Hill& h : hillsAt )
			{
				const double dx = ( u - h.x ) * width / height, dy = v - h.y;
				e += h.a * std::exp( -( dx * dx + dy * dy ) / ( 2.0 * h.r * h.r ) );
			}
			if( u > 0.05 && u < 0.25 && v > 0.70 && v < 0.95 )
				e += 0.04 * noiseAt( x, y + static_cast< int >( frame ) );
			if( u > 0.80 && u < 0.92 && v > 0.12 && v < 0.30 )
				e += 0.2;
			e = std::clamp( e, 0.0, 1.0 );
			unsigned char* px = img.data() + ( static_cast< size_t >( y ) * width + x ) * 4;
			px[ 0 ] = static_cast< unsigned char >( std::lround( 255.0 * e ) );
			px[ 1 ] = static_cast< unsigned char >( std::lround( 255.0 * std::clamp( 0.8 * e + 0.2 * v, 0.0, 1.0 ) ) );
			px[ 2 ] = static_cast< unsigned char >( std::lround( 255.0 * std::clamp( 1.0 - e * u, 0.0, 1.0 ) ) );
			px[ 3 ] = 255;
		}
	return img;
}

std::vector< float > cardSpectrum( int64_t frame )
{
	std::vector< float > bins( 64, 0.0f );
	const double phase = static_cast< double >( frame % 30 ) / 60.0;
	const float kick   = static_cast< float >( 0.7 * std::exp( -phase / 0.08 ) );
	for( int i = 0; i < 64; ++i )
		bins[ static_cast< size_t >( i ) ] = i < 8 ? kick : 0.02f + 0.01f * static_cast< float >( ( frame + i ) % 3 );
	return bins;
}

//---------------------------------------------------------------------------
// --bench
//---------------------------------------------------------------------------
double benchAt( const std::vector< std::string >& settings, int width, int height, int frames )
{
	Session session;
	session.floatOutput = false;
	for( const std::string& setting : settings )
	{
		std::string error;
		applySetting( session.plugin, setting, error );
	}
	if( !session.begin( width, height ) )
		return -1.0;

	std::vector< std::vector< unsigned char > > loop;
	for( int i = 0; i < 4; ++i )
		loop.push_back( buildCard( width, height, i * 7 ) );

	const int warmup = 20;
	for( int frame = 0; frame < warmup; ++frame )
		session.render( frame, loop[ static_cast< size_t >( frame ) % loop.size() ] );
	glFinish();

	//Best of three: the GPU is shared with other builds on this machine.
	double best   = 1e9;
	int64_t frame = warmup;
	for( int run = 0; run < 3; ++run )
	{
		const auto start = std::chrono::steady_clock::now();
		for( int i = 0; i < frames; ++i, ++frame )
			session.renderAt( frame );
		glFinish();
		const double seconds = std::chrono::duration< double >( std::chrono::steady_clock::now() - start ).count();
		best                 = std::min( best, seconds * 1000.0 / frames );
	}
	session.end();
	return best;
}

int runBench( const std::vector< std::string >& settings, int frames )
{
	struct Size
	{
		const char* name;
		int width, height;
	};
	const Size sizes[] = { { "1280x720  ", 1280, 720 }, { "1920x1080 ", 1920, 1080 }, { "3840x2160 ", 3840, 2160 } };
	std::printf( "%d frames each, best of three runs, after a 20-frame warm-up, glFinish both sides.\n\n", frames );
	std::printf( "resolution     ms/frame   %% of a 60fps frame   Smooth 1 (sigma 16)\n" );
	std::vector< std::string > heavy = settings;
	heavy.push_back( "Smooth=1" );
	for( const Size& size : sizes )
	{
		const double ms = benchAt( settings, size.width, size.height, frames );
		const double hv = benchAt( heavy, size.width, size.height, frames );
		std::printf( "%s    %7.3f        %5.1f%%             %7.3f\n", size.name, ms, ms / 16.667 * 100.0, hv );
	}
	std::printf( "\nThree passes at the defaults (height, two blur axes of radius 12, the map).\n"
	             "Smooth at its maximum makes the blur 97 taps an axis.\n" );
	return 0;
}

//---------------------------------------------------------------------------
// --glstate. The host's GL state, handed back as it was found.
//
// FFGL's own rule is "default in, default out", and the SDK's Scoped*
// bindings are built on it: every one clears to 0 on exit rather than
// restoring. The fleet's rule, from Resolume Arena 7.29, is "hand back what
// was found". So this hands the plugin a state as far from default as a host
// could make it -- its own draw and read framebuffers, viewport, program,
// vertex array, array buffer, textures on three units with the fourth
// active, blending on, a clear colour, odd pack and unpack alignments,
// scissor, depth test and culling on -- and reads every item back after
// InitGL, after five frames (Smooth 0, which allocates the ground; again;
// Smooth back up, which allocates the two blur buffers; an input resize,
// which reallocates all three; again) and after DeInitGL.
//
// Then the picture: three frames of the card under that state, blending on,
// must be byte-identical to the same three under a clean one. v0.1.0 drew
// its passes with whatever blending it was handed.
//---------------------------------------------------------------------------
struct GlSnapshot
{
	GLint drawFramebuffer = 0, readFramebuffer = 0, viewport[ 4 ] = {}, program = 0, vertexArray = 0, arrayBuffer = 0,
	      activeUnit = 0, texture[ 4 ] = {};
	GLint blendFunc[ 4 ] = {}, blendEquation[ 2 ] = {}, packAlignment = 0, unpackAlignment = 0, scissorBox[ 4 ] = {};
	GLfloat clear[ 4 ] = {};
	GLboolean blend = GL_FALSE, scissor = GL_FALSE, depth = GL_FALSE, cull = GL_FALSE, mask[ 4 ] = {};

	static GlSnapshot Read()
	{
		GlSnapshot s;
		glGetIntegerv( GL_DRAW_FRAMEBUFFER_BINDING, &s.drawFramebuffer );
		glGetIntegerv( GL_READ_FRAMEBUFFER_BINDING, &s.readFramebuffer );
		glGetIntegerv( GL_VIEWPORT, s.viewport );
		glGetIntegerv( GL_CURRENT_PROGRAM, &s.program );
		glGetIntegerv( GL_VERTEX_ARRAY_BINDING, &s.vertexArray );
		glGetIntegerv( GL_ARRAY_BUFFER_BINDING, &s.arrayBuffer );
		glGetIntegerv( GL_ACTIVE_TEXTURE, &s.activeUnit );
		for( int unit = 0; unit < 4; ++unit )
		{
			glActiveTexture( static_cast< GLenum >( GL_TEXTURE0 + unit ) );
			glGetIntegerv( GL_TEXTURE_BINDING_2D, &s.texture[ unit ] );
		}
		glActiveTexture( static_cast< GLenum >( s.activeUnit ) );
		glGetIntegerv( GL_BLEND_SRC_RGB, &s.blendFunc[ 0 ] );
		glGetIntegerv( GL_BLEND_DST_RGB, &s.blendFunc[ 1 ] );
		glGetIntegerv( GL_BLEND_SRC_ALPHA, &s.blendFunc[ 2 ] );
		glGetIntegerv( GL_BLEND_DST_ALPHA, &s.blendFunc[ 3 ] );
		glGetIntegerv( GL_BLEND_EQUATION_RGB, &s.blendEquation[ 0 ] );
		glGetIntegerv( GL_BLEND_EQUATION_ALPHA, &s.blendEquation[ 1 ] );
		glGetIntegerv( GL_PACK_ALIGNMENT, &s.packAlignment );
		glGetIntegerv( GL_UNPACK_ALIGNMENT, &s.unpackAlignment );
		glGetIntegerv( GL_SCISSOR_BOX, s.scissorBox );
		glGetFloatv( GL_COLOR_CLEAR_VALUE, s.clear );
		s.blend   = glIsEnabled( GL_BLEND );
		s.scissor = glIsEnabled( GL_SCISSOR_TEST );
		s.depth   = glIsEnabled( GL_DEPTH_TEST );
		s.cull    = glIsEnabled( GL_CULL_FACE );
		glGetBooleanv( GL_COLOR_WRITEMASK, s.mask );
		return s;
	}
};

constexpr int kGlStateItems = 22;

int compareGlState( const char* when, const GlSnapshot& a, const GlSnapshot& b )
{
	int changed = 0;
	std::string names;
	auto item = [ & ]( bool same, const char* name ) {
		if( same )
			return;
		++changed;
		names += std::string( " " ) + name;
	};
	auto same4 = []( const auto* x, const auto* y ) { return x[ 0 ] == y[ 0 ] && x[ 1 ] == y[ 1 ] && x[ 2 ] == y[ 2 ] && x[ 3 ] == y[ 3 ]; };
	item( a.drawFramebuffer == b.drawFramebuffer, "draw-framebuffer" );
	item( a.readFramebuffer == b.readFramebuffer, "read-framebuffer" );
	item( same4( a.viewport, b.viewport ), "viewport" );
	item( a.program == b.program, "program" );
	item( a.vertexArray == b.vertexArray, "vertex-array" );
	item( a.arrayBuffer == b.arrayBuffer, "array-buffer" );
	item( a.activeUnit == b.activeUnit, "active-unit" );
	item( a.texture[ 0 ] == b.texture[ 0 ], "unit-0-texture" );
	item( a.texture[ 1 ] == b.texture[ 1 ], "unit-1-texture" );
	item( a.texture[ 2 ] == b.texture[ 2 ], "unit-2-texture" );
	item( a.texture[ 3 ] == b.texture[ 3 ], "unit-3-texture" );
	item( a.blend == b.blend, "blend" );
	item( same4( a.blendFunc, b.blendFunc ), "blend-func" );
	item( a.blendEquation[ 0 ] == b.blendEquation[ 0 ] && a.blendEquation[ 1 ] == b.blendEquation[ 1 ], "blend-equation" );
	item( same4( a.clear, b.clear ), "clear-colour" );
	item( a.packAlignment == b.packAlignment, "pack-alignment" );
	item( a.unpackAlignment == b.unpackAlignment, "unpack-alignment" );
	item( a.scissor == b.scissor, "scissor" );
	item( same4( a.scissorBox, b.scissorBox ), "scissor-box" );
	item( a.depth == b.depth, "depth-test" );
	item( a.cull == b.cull, "cull-face" );
	item( same4( a.mask, b.mask ), "colour-mask" );
	report( changed == 0, false, "glstate: %-54s %d of %d state items changed%s", when, changed, kGlStateItems,
	        changed == 0 ? "" : ( ":" + names ).c_str() );
	return changed;
}

GLuint compileStage( GLenum kind, const char* text )
{
	const GLuint shader = glCreateShader( kind );
	glShaderSource( shader, 1, &text, nullptr );
	glCompileShader( shader );
	GLint ok = GL_FALSE;
	glGetShaderiv( shader, GL_COMPILE_STATUS, &ok );
	if( ok == GL_TRUE )
		return shader;
	glDeleteShader( shader );
	return 0;
}

/// A host program of its own, so "the program" is something other than 0.
GLuint buildHostProgram()
{
	const GLuint vs = compileStage( GL_VERTEX_SHADER, "#version 410 core\nvoid main() { gl_Position = vec4( 0.0 ); }\n" );
	const GLuint fs = compileStage( GL_FRAGMENT_SHADER, "#version 410 core\nout vec4 c;\nvoid main() { c = vec4( 1.0 ); }\n" );
	if( vs == 0 || fs == 0 )
		return 0;
	const GLuint program = glCreateProgram();
	glAttachShader( program, vs );
	glAttachShader( program, fs );
	glLinkProgram( program );
	glDeleteShader( vs );
	glDeleteShader( fs );
	GLint ok = GL_FALSE;
	glGetProgramiv( program, GL_LINK_STATUS, &ok );
	return ok == GL_TRUE ? program : 0;
}

int runGlState()
{
	std::printf( "glstate: the host's GL state is handed back as it was found, and does not reach the picture\n\n" );
	const int failuresBefore = g_failures;

	constexpr int kW = 320, kH = 180;
	constexpr int kSmallW = 256, kSmallH = 144;

	//Everything the harness needs, made under a clean state before the
	//host's is applied.
	const std::vector< unsigned char > card  = flipRows( buildCard( kW, kH, 0 ), kW, kH );
	const std::vector< unsigned char > small = flipRows( buildCard( kSmallW, kSmallH, 0 ), kSmallW, kSmallH );
	const GLuint source      = makeTexture( kW, kH, GL_RGBA8, GL_UNSIGNED_BYTE, card.data() );
	const GLuint sourceSmall = makeTexture( kSmallW, kSmallH, GL_RGBA8, GL_UNSIGNED_BYTE, small.data() );
	const GLuint outputTex   = makeTexture( kW, kH, GL_RGBA8, GL_UNSIGNED_BYTE, nullptr );
	const GLuint outputFBO   = makeFramebuffer( outputTex );
	const GLuint readTex     = makeTexture( 16, 16, GL_RGBA8, GL_UNSIGNED_BYTE, nullptr );
	const GLuint readFBO     = makeFramebuffer( readTex );
	glBindFramebuffer( GL_FRAMEBUFFER, 0 );

	const GLuint hostTex0 = makeTexture( 4, 4, GL_RGBA8, GL_UNSIGNED_BYTE, nullptr );
	const GLuint hostTex1 = makeTexture( 4, 4, GL_RGBA8, GL_UNSIGNED_BYTE, nullptr );
	const GLuint hostTex3 = makeTexture( 4, 4, GL_RGBA8, GL_UNSIGNED_BYTE, nullptr );
	GLuint hostArray = 0, hostBuffer = 0;
	glGenVertexArrays( 1, &hostArray );
	glGenBuffers( 1, &hostBuffer );
	glBindBuffer( GL_ARRAY_BUFFER, hostBuffer );
	const float someVertices[ 4 ] = {};
	glBufferData( GL_ARRAY_BUFFER, sizeof( someVertices ), someVertices, GL_STATIC_DRAW );
	glBindBuffer( GL_ARRAY_BUFFER, 0 );
	const GLuint hostProgram = buildHostProgram();
	report( hostProgram != 0, false, "glstate: the host's own program links" );

	auto hostState = [ & ]( int vx, int vy, int vw, int vh ) {
		glBindFramebuffer( GL_DRAW_FRAMEBUFFER, outputFBO );
		glBindFramebuffer( GL_READ_FRAMEBUFFER, readFBO );
		glViewport( vx, vy, vw, vh );
		glUseProgram( hostProgram );
		glBindVertexArray( hostArray );
		glBindBuffer( GL_ARRAY_BUFFER, hostBuffer );
		glActiveTexture( GL_TEXTURE0 );
		glBindTexture( GL_TEXTURE_2D, hostTex0 );
		glActiveTexture( GL_TEXTURE1 );
		glBindTexture( GL_TEXTURE_2D, hostTex1 );
		glActiveTexture( GL_TEXTURE2 );
		glBindTexture( GL_TEXTURE_2D, 0 );
		glActiveTexture( GL_TEXTURE3 );
		glBindTexture( GL_TEXTURE_2D, hostTex3 );
		glEnable( GL_BLEND );
		glBlendFuncSeparate( GL_SRC_ALPHA, GL_ONE, GL_ONE, GL_ONE_MINUS_SRC_ALPHA );
		glBlendEquation( GL_FUNC_ADD );
		glClearColor( 0.1f, 0.2f, 0.3f, 0.4f );
		glPixelStorei( GL_PACK_ALIGNMENT, 2 );
		glPixelStorei( GL_UNPACK_ALIGNMENT, 8 );
		glEnable( GL_SCISSOR_TEST );
		glScissor( vx, vy, vw, vh );
		glEnable( GL_DEPTH_TEST );
		glEnable( GL_CULL_FACE );
	};
	auto cleanState = [ & ]() {
		glBindFramebuffer( GL_FRAMEBUFFER, 0 );
		glUseProgram( 0 );
		glBindVertexArray( 0 );
		glBindBuffer( GL_ARRAY_BUFFER, 0 );
		for( int unit = 3; unit >= 0; --unit )
		{
			glActiveTexture( static_cast< GLenum >( GL_TEXTURE0 + unit ) );
			glBindTexture( GL_TEXTURE_2D, 0 );
		}
		glDisable( GL_BLEND );
		glBlendFunc( GL_ONE, GL_ZERO );
		glClearColor( 0.0f, 0.0f, 0.0f, 0.0f );
		glPixelStorei( GL_PACK_ALIGNMENT, 4 );
		glPixelStorei( GL_UNPACK_ALIGNMENT, 4 );
		glDisable( GL_SCISSOR_TEST );
		glDisable( GL_DEPTH_TEST );
		glDisable( GL_CULL_FACE );
	};

	FFGLTextureStruct input        = {};
	FFGLTextureStruct* inputs[ 1 ] = { &input };
	auto feed                      = [ & ]( GLuint texture, int w, int h ) {
		input.Width = input.HardwareWidth = static_cast< FFUInt32 >( w );
		input.Height = input.HardwareHeight = static_cast< FFUInt32 >( h );
		input.Handle                        = texture;
	};
	ProcessOpenGLStruct process = {};
	process.numInputTextures    = 1;
	process.inputTextures       = inputs;
	process.HostFBO             = outputFBO;
	FFGLViewportStruct viewport = { 0, 0, static_cast< FFUInt32 >( kW ), static_cast< FFUInt32 >( kH ) };

	//---------------------------------------------------------------
	// The state, item by item.
	//---------------------------------------------------------------
	int changed = 0;
	while( glGetError() != GL_NO_ERROR )
	{
	}
	{
		Contour plugin;
		plugin.SetClockScaleForTest( 1.0 );

		hostState( 3, 5, 200, 100 );
		GlSnapshot before      = GlSnapshot::Read();
		const bool initialised = plugin.InitGL( &viewport ) == FF_SUCCESS;
		changed += compareGlState( "InitGL", before, GlSnapshot::Read() );
		report( initialised, false, "glstate: InitGL succeeds under the host's state" );
		if( !initialised )
			return 1;

		const float smoothDefault = plugin.GetFloatParameter( Contour::PT_SMOOTH );
		struct Step
		{
			const char* name;
			std::function< void() > before;
		};
		const Step steps[] = {
			{ "frame 1 (Smooth 0: allocates and clears the ground)", [ & ]() { feed( source, kW, kH ); plugin.SetFloatParameter( Contour::PT_SMOOTH, 0.0f ); } },
			{ "frame 2", [ & ]() {} },
			{ "frame 3 (Smooth back: allocates the blur's two)", [ & ]() { plugin.SetFloatParameter( Contour::PT_SMOOTH, smoothDefault ); } },
			{ "frame 4 (input resized: all three reallocate)", [ & ]() { feed( sourceSmall, kSmallW, kSmallH ); } },
			{ "frame 5", [ & ]() {} },
		};
		int frame = 0;
		for( const Step& step : steps )
		{
			step.before();
			plugin.SetTime( ( frame++ ) / 60.0 );
			hostState( 3, 5, 200, 100 );
			before          = GlSnapshot::Read();
			const bool drew = plugin.ProcessOpenGL( &process ) == FF_SUCCESS;
			changed += compareGlState( step.name, before, GlSnapshot::Read() );
			if( !drew )
				report( false, false, "glstate: %s: ProcessOpenGL failed", step.name );
		}

		hostState( 3, 5, 200, 100 );
		before = GlSnapshot::Read();
		plugin.DeInitGL();
		changed += compareGlState( "DeInitGL", before, GlSnapshot::Read() );
		const GLenum error = glGetError();
		report( error == GL_NO_ERROR, false, "glstate: no GL error across all of it (0x%04x)", error );
	}

	//---------------------------------------------------------------
	// The picture: the host's state must not reach it.
	//---------------------------------------------------------------
	auto render = [ & ]( bool underHost ) {
		cleanState();
		Contour plugin;
		plugin.SetClockScaleForTest( 1.0 );
		std::vector< unsigned char > pixels( static_cast< size_t >( kW ) * kH * 4 );
		if( plugin.InitGL( &viewport ) != FF_SUCCESS )
			return pixels;
		feed( source, kW, kH );
		for( int frame = 0; frame < 3; ++frame )
		{
			if( underHost )
				hostState( 0, 0, kW, kH );
			else
			{
				cleanState();
				glBindFramebuffer( GL_FRAMEBUFFER, outputFBO );
				glViewport( 0, 0, kW, kH );
			}
			glClear( GL_COLOR_BUFFER_BIT );
			plugin.SetTime( frame / 60.0 );
			plugin.ProcessOpenGL( &process );
		}
		cleanState();
		glBindFramebuffer( GL_FRAMEBUFFER, outputFBO );
		glPixelStorei( GL_PACK_ALIGNMENT, 1 );
		glReadPixels( 0, 0, kW, kH, GL_RGBA, GL_UNSIGNED_BYTE, pixels.data() );
		plugin.DeInitGL();
		cleanState();
		return pixels;
	};
	const std::vector< unsigned char > plain     = render( false );
	const std::vector< unsigned char > underHost = render( true );
	size_t differing = 0;
	int worst        = 0;
	for( size_t i = 0; i < plain.size(); ++i )
	{
		const int d = std::abs( static_cast< int >( plain[ i ] ) - static_cast< int >( underHost[ i ] ) );
		differing += d != 0 ? 1 : 0;
		worst = std::max( worst, d );
	}
	report( differing == 0, false,
	        "glstate: three frames under the host's state (blending on) are byte-identical to three under a clean one "
	        "(%zu of %zu bytes differ, worst by %d)",
	        differing, plain.size(), worst );

	glDeleteProgram( hostProgram );
	glDeleteBuffers( 1, &hostBuffer );
	glDeleteVertexArrays( 1, &hostArray );
	const GLuint textures[] = { source, sourceSmall, outputTex, readTex, hostTex0, hostTex1, hostTex3 };
	glDeleteTextures( static_cast< GLsizei >( sizeof( textures ) / sizeof( textures[ 0 ] ) ), textures );
	glDeleteFramebuffers( 1, &outputFBO );
	glDeleteFramebuffers( 1, &readFBO );

	std::printf( "glstate: %d state items changed in all\n", changed );
	return g_failures - failuresBefore;
}

//---------------------------------------------------------------------------
// --diag. The constructor touches no disk, and the log folder is made
// without a shell, quotes and all.
//
// v0.1.0's constructor called diag::init(), which ran
// std::system( "mkdir -p '<path>'" ): a shell spawned inside the host from the
// first constructor in the process -- Arena 7.29 builds one instance while it
// deinitialises another on a different thread, so a constructor has to take
// microseconds --
// and an apostrophe anywhere in the path (a home folder called O'Brien is
// enough) closed the quoted word early, so the folder was never made and the
// one message the log exists for, which shader would not compile, went
// nowhere. Now the constructor touches nothing and InitGL makes the folder
// with mkdir(2). Run in a process of its own: diag::init() happens once per
// process.
//
// The constructor's time is reported, not asserted: a time is a property of
// the machine. What is asserted is that it left the disk alone.
//---------------------------------------------------------------------------
bool folderIsEmpty( const std::string& path )
{
	DIR* dir = opendir( path.c_str() );
	if( dir == nullptr )
		return false;
	bool empty = true;
	while( const dirent* entry = readdir( dir ) )
		if( std::strcmp( entry->d_name, "." ) != 0 && std::strcmp( entry->d_name, ".." ) != 0 )
			empty = false;
	closedir( dir );
	return empty;
}

void removeTree( const std::string& path )
{
	if( DIR* dir = opendir( path.c_str() ) )
	{
		while( const dirent* entry = readdir( dir ) )
		{
			if( std::strcmp( entry->d_name, "." ) == 0 || std::strcmp( entry->d_name, ".." ) == 0 )
				continue;
			removeTree( path + "/" + entry->d_name );
		}
		closedir( dir );
		rmdir( path.c_str() );
	}
	else
		unlink( path.c_str() );
}

int runDiag()
{
	std::printf( "diag: the constructor touches no disk; the log folder is made without a shell, quotes and all\n\n" );

	const char* const tmp = std::getenv( "TMPDIR" );
	std::string base      = std::string( tmp != nullptr && *tmp != '\0' ? tmp : "/tmp" );
	if( base.back() != '/' )
		base += '/';
	base += "cntest-diag-XXXXXX";
	if( mkdtemp( base.data() ) == nullptr )
	{
		std::fprintf( stderr, "could not make a scratch folder under %s\n", base.c_str() );
		return 1;
	}
	const std::string folder = base + "/O'Brien's \"logs\"/contour";
	setenv( "CONTOUR_LOG_DIR", folder.c_str(), 1 );

	//The first constructor in the process, as Arena's first instance is.
	const auto before = std::chrono::steady_clock::now();
	{
		Contour plugin;
	}
	const auto after = std::chrono::steady_clock::now();
	report( folderIsEmpty( base ), false, "diag: the constructor (and the destructor) left the disk alone" );
	std::printf( "  info  the first constructor and destructor took %.1f us (Arena wants microseconds)\n",
	             std::chrono::duration< double, std::micro >( after - before ).count() );

	//What InitGL does first.
	contour::diag::init();
	contour::diag::info( "cntest --diag probe" );
	std::ifstream log( contour::diag::logPath() );
	std::stringstream text;
	text << log.rdbuf();
	struct stat info
	{
	};
	const bool made = ::stat( folder.c_str(), &info ) == 0 && S_ISDIR( info.st_mode );
	report( made, false, "diag: the log folder exists, with an apostrophe and double quotes in its path" );
	report( text.str().find( "cntest --diag probe" ) != std::string::npos, false, "diag: and the log in it holds the line written" );
	if( g_failures == 0 )
		std::printf( "diag: the first constructor took %.0f us and touched no disk; InitGL's log folder made through quotes\n",
		             std::chrono::duration< double, std::micro >( after - before ).count() );

	removeTree( base );
	return g_failures;
}

//---------------------------------------------------------------------------
// --dump-shaders
//---------------------------------------------------------------------------
int dumpShaders( const std::string& dir )
{
	namespace sh = contour::shaders;
	const std::pair< const char*, const char* > files[] = {
		{ "vertex.vert", sh::kVertex },
		{ "height.frag", sh::kHeight },
		{ "blur.frag", sh::kBlur },
		{ "map.frag", sh::kMap },
	};
	for( const auto& f : files )
	{
		std::ofstream out( dir + "/" + f.first );
		if( !out )
		{
			std::fprintf( stderr, "cannot write %s/%s\n", dir.c_str(), f.first );
			return 1;
		}
		out << f.second;
	}
	std::printf( "wrote %zu shaders to %s\n", sizeof( files ) / sizeof( files[ 0 ] ), dir.c_str() );
	return 0;
}

//---------------------------------------------------------------------------
// --pipe cue sheet: one 'frame Name Value' per line, the fleet's format.
//---------------------------------------------------------------------------
using Track = std::vector< std::pair< int, float > >;

std::map< std::string, Track > loadScript( const std::string& path, std::string& error )
{
	std::map< std::string, Track > tracks;
	std::ifstream file( path );
	if( !file )
	{
		error = "cannot open " + path;
		return tracks;
	}
	std::string line;
	int lineNumber = 0;
	while( std::getline( file, line ) )
	{
		++lineNumber;
		const size_t hash = line.find( '#' );
		if( hash != std::string::npos )
			line.erase( hash );
		std::istringstream in( line );
		int frame = 0;
		if( !( in >> frame ) )
			continue;
		std::vector< std::string > words;
		std::string word;
		while( in >> word )
			words.push_back( word );
		if( words.size() < 2 )
		{
			error = path + ":" + std::to_string( lineNumber ) + ": expected `frame Parameter Name value`";
			return {};
		}
		const float value = std::strtof( words.back().c_str(), nullptr );
		words.pop_back();
		std::string name = words.front();
		for( size_t i = 1; i < words.size(); ++i )
			name += " " + words[ i ];
		tracks[ name ].emplace_back( frame, value );
	}
	for( auto& entry : tracks )
		std::sort( entry.second.begin(), entry.second.end() );
	return tracks;
}

float valueAt( const Track& track, int frame )
{
	if( track.empty() )
		return 0.0f;
	if( frame <= track.front().first )
		return track.front().second;
	if( frame >= track.back().first )
		return track.back().second;
	for( size_t i = 1; i < track.size(); ++i )
		if( frame <= track[ i ].first )
		{
			const auto& a    = track[ i - 1 ];
			const auto& b    = track[ i ];
			const float span = static_cast< float >( b.first - a.first );
			const float t    = span > 0.0f ? static_cast< float >( frame - a.first ) / span : 1.0f;
			return a.second + ( b.second - a.second ) * t;
		}
	return track.back().second;
}

//---------------------------------------------------------------------------
void usage()
{
	std::printf(
		"cntest -- render and measure the Contour survey map\n"
		"\n"
		"  --out PATH          render the moving terrain card through the plugin (default /tmp/contour.png)\n"
		"  --size WxH          raster (default 1280x720). Not --width: that is a check\n"
		"  --frames N          frames to render before reading back (default 40)\n"
		"  --repeat N          draw every frame N times at the same host time, as Resolume does for its\n"
		"                      preview, output and thumbnails (default 1); the picture must not change\n"
		"  --fps N             synthetic frame rate driving the clock (default 60)\n"
		"  --set \"Name=V\"      set a parameter by its display name (element index for options). Repeatable.\n"
		"  --list              every parameter, its kind, default and range\n"
		"\n"
		"  checks that render, at --size:\n"
		"  --count             contours crossed along a ramp: an exact integer\n"
		"  --spacing           isolines interval / g apart, whole-pixel and fractional\n"
		"  --width             one pen width on slopes spanning 8:1\n"
		"  --hillshade         planes shade to the closed-form cartographic hillshade\n"
		"  --sea               water exactly below sea level; the shoreline centred on its isoline\n"
		"  --index             every Nth contour, and only those, heavy\n"
		"  --flat              a noisy plateau lying on a level draws nothing (the guard)\n"
		"  --audio             the music raises the sea; the onset detector is primed\n"
		"  --resize            a resize mid-run keeps the drive and leaves no stale buffer\n"
		"  --glstate           the host's GL state handed back as found, and kept out of the picture\n"
		"  --negative          every check above can fail\n"
		"  --perturb BITS      run the checks verbosely against a perturbed model (bits in Controls.h)\n"
		"\n"
		"  checks that need no GL:\n"
		"  --controls          every control mapping against the README's statement\n"
		"  --detector          the sea's audio detector: primed, its gain and releases, jumps\n"
		"  --clock             a six-day millisecond clock drives the sea as a fresh one does\n"
		"  --names             nothing the host will silently truncate\n"
		"  --diag              the constructor touches no disk; the log folder made without a shell.\n"
		"                      Alone: it has to reach the log's set-up first\n"
		"  --offline           all four, and their negative controls; says loudly what it skipped. For CI.\n"
		"  --allow-no-gl       with the rendering checks: SKIP loudly, not FAIL, when no GL 4.1 context exists\n"
		"  --software          render on Apple's software renderer, which is what a GitHub macOS runner gets\n"
		"\n"
		"  --bench             time ProcessOpenGL at 720p, 1080p and 4K\n"
		"  --dump-shaders DIR  write the exact GLSL the plugin compiles\n"
		"  --pipe              raw RGBA frames on stdin, raw RGBA frames on stdout\n"
		"  --script PATH       parameter cues for --pipe: 'frame Name Value'\n"
		"  --help\n" );
}
} // namespace

int main( int argc, char** argv )
{
	std::string outPath = "/tmp/contour.png";
	std::string scriptPath;
	std::string dumpDir;
	int width      = 1280;
	int height     = 720;
	int frames     = 40;
	int repeat     = 1;
	int failRender = -1;
	int perturb    = 0;
	double fps     = 60.0;
	bool wantList  = false;
	bool wantBench = false;
	bool wantPipe  = false;
	bool allowNoGL = false;
	bool software  = false;
	bool wantDiag  = false;
	std::vector< std::string > settings;
	std::vector< std::string > checks;

	const std::set< std::string > rendered = { "--count", "--spacing", "--width", "--hillshade", "--sea", "--index",
		                                       "--flat", "--audio", "--resize", "--glstate", "--negative" };
	const std::set< std::string > offline  = { "--controls", "--detector", "--clock", "--names", "--negative-offline" };

	for( int i = 1; i < argc; ++i )
	{
		const std::string argument = argv[ i ];
		const bool hasNext         = i + 1 < argc;
		if( argument == "--help" || argument == "-h" )
		{
			usage();
			return 0;
		}
		else if( argument == "--out" && hasNext )
			outPath = argv[ ++i ];
		else if( argument == "--script" && hasNext )
			scriptPath = argv[ ++i ];
		else if( argument == "--dump-shaders" && hasNext )
			dumpDir = argv[ ++i ];
		else if( argument == "--size" && hasNext )
		{
			const std::string size = argv[ ++i ];
			const size_t x         = size.find( 'x' );
			if( x == std::string::npos )
			{
				std::fprintf( stderr, "--size wants WxH\n" );
				return 2;
			}
			width  = std::atoi( size.substr( 0, x ).c_str() );
			height = std::atoi( size.substr( x + 1 ).c_str() );
		}
		else if( argument == "--frames" && hasNext )
			frames = std::atoi( argv[ ++i ] );
		else if( argument == "--repeat" && hasNext )
			repeat = std::atoi( argv[ ++i ] );
		else if( argument == "--fps" && hasNext )
			fps = std::strtod( argv[ ++i ], nullptr );
		else if( argument == "--set" && hasNext )
			settings.push_back( argv[ ++i ] );
		else if( argument == "--perturb" && hasNext )
			perturb = std::atoi( argv[ ++i ] );//run the checks verbosely against a perturbed model (Controls.h)
		else if( argument == "--fail-render-at" && hasNext )
			failRender = std::atoi( argv[ ++i ] );//test hook: verify.sh proves --pipe exits 1 on a failed render
		else if( argument == "--list" )
			wantList = true;
		else if( argument == "--bench" )
			wantBench = true;
		else if( argument == "--pipe" )
			wantPipe = true;
		else if( argument == "--allow-no-gl" )
			allowNoGL = true;
		else if( argument == "--software" )
			software = true;
		else if( argument == "--diag" )
			wantDiag = true;
		else if( argument == "--offline" )
			for( const char* m : { "--controls", "--detector", "--clock", "--names", "--negative-offline" } )
				checks.push_back( m );
		else if( rendered.count( argument ) || offline.count( argument ) )
			checks.push_back( argument );
		else
		{
			std::fprintf( stderr, "unknown argument: %s\n", argument.c_str() );
			usage();
			return 2;
		}
	}

	if( width < 3 || height < 3 || frames <= 0 || fps <= 0.0 || repeat <= 0 )
	{
		std::fprintf( stderr, "width and height must be at least 3, frames, fps and repeat positive\n" );
		return 2;
	}

	//Before anything that could construct a plugin or reach the log.
	if( wantDiag )
	{
		runDiag();
		std::printf( "\n%d checks, %d failed\n", g_checks, g_failures );
		return g_failures == 0 ? 0 : 1;
	}

	if( !dumpDir.empty() )
		return dumpShaders( dumpDir );

	if( wantList )
	{
		//No GL needed: answered before a context is made, so it works in CI.
		Contour plugin;
		std::printf( "%3s  %-16s  %-9s  %-8s  %s\n", "id", "name", "kind", "default", "range" );
		for( const NamedParameter& p : listParameters( plugin ) )
			std::printf( "%3u  %-16s  %-9s  %.4f    [%g..%g]\n", p.index, p.name.c_str(), kindName( p ), p.value, p.low, p.high );
		return 0;
	}

	if( !checks.empty() )
	{
		//The checks with no GL first; a context only if a rendering one asks.
		bool needGL     = false;
		bool offlineRan = false;
		for( const std::string& check : checks )
		{
			if( check == "--controls" )
				runControls();
			else if( check == "--detector" )
				runDetector( perturb );
			else if( check == "--clock" )
				runClock( perturb );
			else if( check == "--names" )
				runNames();
			else if( check == "--negative-offline" )
			{
				runNegativeOffline();
				offlineRan = true;
			}
			else
			{
				needGL = true;
				continue;
			}
			std::printf( "\n" );
		}
		if( offlineRan )
			std::printf( "   OFFLINE: --count, --spacing, --width, --hillshade, --sea, --index, --flat, --audio,\n"
			             "   --resize and their negative controls were NOT run. Nothing here drew a pixel\n"
			             "   through a GL driver; the shaders were not exercised, only (in CI) compiled by glslc.\n\n" );

		if( needGL )
		{
			CGLContextObj context = createContext( software );
			if( context == nullptr && allowNoGL )
				std::printf( "   SKIP  could not create an OpenGL 4.1 core context, accelerated or software.\n"
				             "         The rendering checks and their negative controls were NOT run.\n" );
			else if( context == nullptr )
			{
				std::printf( "   FAIL  could not create an OpenGL 4.1 core context\n" );
				++g_failures;
			}
			else
			{
				//Which renderer the numbers below came from: CI's is not the
				//dev Mac's, and the difference has mattered (--resize).
				const GLubyte* renderer = glGetString( GL_RENDERER );
				const GLubyte* version  = glGetString( GL_VERSION );
				std::printf( "GL: %s, %s\n\n", renderer ? reinterpret_cast< const char* >( renderer ) : "unknown",
				             version ? reinterpret_cast< const char* >( version ) : "unknown" );
				for( const std::string& check : checks )
				{
					if( check == "--count" )
						runCount( width, height, perturb );
					else if( check == "--spacing" )
						runSpacing( width, height, perturb );
					else if( check == "--width" )
						runWidth( width, height, perturb );
					else if( check == "--hillshade" )
						runHillshade( width, height, perturb );
					else if( check == "--sea" )
						runSea( width, height, perturb );
					else if( check == "--index" )
						runIndex( width, height, perturb );
					else if( check == "--flat" )
						runFlat( width, height, perturb );
					else if( check == "--audio" )
						runAudio( width, height, perturb );
					else if( check == "--resize" )
						runResize( width, height, perturb );
					else if( check == "--glstate" )
						runGlState();
					else if( check == "--negative" )
						runNegative( width, height );
					else
						continue;
					std::printf( "\n" );
				}
				CGLSetCurrentContext( nullptr );
				CGLDestroyContext( context );
			}
		}
		std::printf( "%d checks, %d failed\n", g_checks, g_failures );
		return g_failures == 0 ? 0 : 1;
	}

	CGLContextObj context = createContext( software );
	if( context == nullptr )
	{
		std::fprintf( stderr, "could not create an OpenGL context\n" );
		return 1;
	}
	auto finish = [ & ]( int result ) {
		CGLSetCurrentContext( nullptr );
		CGLDestroyContext( context );
		return result;
	};

	if( wantBench )
		return finish( runBench( settings, frames < 40 ? 60 : frames ) );

	Session session;
	session.floatOutput = false;
	session.fps         = fps;
	for( const std::string& setting : settings )
	{
		std::string error;
		if( applySetting( session.plugin, setting, error ) )
			continue;
		std::fprintf( stderr, "--set %s: %s\n", setting.c_str(), error.c_str() );
		return finish( 2 );
	}

	if( wantPipe )
	{
		//Everything but the video goes to stderr: one stray byte in stdout is
		//a torn frame for the rest of the reel.
		std::map< unsigned int, Track > automation;
		if( !scriptPath.empty() )
		{
			std::string error;
			const std::map< std::string, Track > tracks = loadScript( scriptPath, error );
			if( !error.empty() )
			{
				std::fprintf( stderr, "%s\n", error.c_str() );
				return finish( 2 );
			}
			for( const auto& entry : tracks )
			{
				const int index = indexOfParameter( session.plugin, entry.first );
				if( index < 0 )
				{
					std::fprintf( stderr, "script names '%s', which is not a parameter (try --list)\n", entry.first.c_str() );
					return finish( 2 );
				}
				automation[ static_cast< unsigned int >( index ) ] = entry.second;
			}
		}

		//A closed stdout must be a failed write we can see, not a SIGPIPE
		//that kills the process with 141 before it can say so.
		std::signal( SIGPIPE, SIG_IGN );

		if( !session.begin( width, height ) )
			return finish( 1 );

		std::vector< unsigned char > frame( static_cast< size_t >( width ) * height * 4 );
		int status = 0;
		for( int index = 0;; ++index )
		{
			size_t got = 0;
			while( got < frame.size() )
			{
				const ssize_t n = read( STDIN_FILENO, frame.data() + got, frame.size() - got );
				if( n <= 0 )
					break;
				got += static_cast< size_t >( n );
			}
			//A partial frame is the end of the stream, never a frame.
			if( got < frame.size() )
			{
				if( got > 0 )
					std::fprintf( stderr, "partial frame at the end (%zu of %zu bytes, %dx%d): dropped\n", got, frame.size(), width, height );
				break;
			}

			//Through the plugin's own setter, so a cue moves what a slider would.
			for( const auto& track : automation )
				session.plugin.SetFloatParameter( track.first, valueAt( track.second, index ) );

			//Frame n is clocked at n / fps, never the wall clock.
			const bool rendered = index != failRender && session.render( index, frame );
			if( !rendered )
			{
				std::fprintf( stderr, "render failed at frame %d\n", index );
				status = 1;
				break;
			}

			const std::vector< unsigned char > out = session.readBack();
			size_t written                         = 0;
			while( written < out.size() )
			{
				const ssize_t put = write( STDOUT_FILENO, out.data() + written, out.size() - written );
				if( put <= 0 )
					break;
				written += static_cast< size_t >( put );
			}
			//The reader has gone: rendering on into a closed pipe is work
			//nobody will see, and a short frame is worse than none.
			if( written < out.size() )
			{
				std::fprintf( stderr, "stdout closed at frame %d\n", index );
				status = 1;
				break;
			}
		}
		session.end();
		return finish( status );
	}

	if( !session.begin( width, height ) )
		return finish( 1 );
	for( int frame = 0; frame < frames; ++frame )
	{
		session.spectrum( cardSpectrum( frame ) );
		if( !session.render( frame, buildCard( width, height, frame ) ) )
			return finish( 1 );
		//Resolume's repeats: the same instant drawn again, SetTime unmoved.
		for( int again = 1; again < repeat; ++again )
			if( !session.renderAt( frame ) )
				return finish( 1 );
	}

	const std::vector< unsigned char > image = session.readBack();
	session.end();
	if( !writePng( outPath, width, height, image ) )
	{
		std::fprintf( stderr, "could not write %s\n", outPath.c_str() );
		return finish( 1 );
	}
	std::printf( "wrote %s (%dx%d, %d frames, each drawn %d times)\n", outPath.c_str(), width, height, frames, repeat );
	return finish( 0 );
}
